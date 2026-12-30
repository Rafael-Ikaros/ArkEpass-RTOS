#include "usb_epm_responder.h"
#ifndef EPASS_HOST_TEST
#include "screenshot_rtos.h"
#include "syscfg.h"
#include "vfs_storage.h"
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef EPASS_HOST_TEST
#include "FreeRTOS.h"
#include "task.h"
#include "ff.h"
#include "vfs_storage.h"
#endif

#define EPM_CRC32_INIT        0xFFFFFFFFU
#define EPM_RX_STALE_MS       15000ULL
#define EPM_MUT_QUIET_MS      4000ULL

static void note_storage_mutation(epm_responder_t *r);
#define EPM_RX_BASE_CAP       4096U
#define EPM_RX_SHRINK_THRESH  8192U
#define EPM_IO_CHUNK_BYTES    4096U
#define EPM_FAST_GET_MAX      (128U * 1024U)
#define EPM_COALESCE_TX_MAX   8192U
#define EPM_SCREEN_HDR_SIZE   12U
#define EPM_SCREEN_FMT_RGB565 1U
#define EPM_SCREEN_DEF_W      180U
#define EPM_SCREEN_DEF_H      320U
#define EPM_SCREEN_MIN_DIM    16U
#define EPM_SCREEN_MAX_W      240U
#define EPM_SCREEN_MAX_H      360U

/* ============================================================================
 * Helpers: little-endian & IEEE CRC32 (poly 0xEDB88320)
 * ============================================================================ */

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint32_t s_crc32_tab[256];
static bool     s_crc32_tab_inited = false;

static void crc32_init_table(void)
{
    if (s_crc32_tab_inited) return;
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) {
            c = (c & 1U) ? ((c >> 1) ^ 0xEDB88320U) : (c >> 1);
        }
        s_crc32_tab[i] = c;
    }
    s_crc32_tab_inited = true;
}

uint32_t epm_crc32_update(uint32_t crc_state, const uint8_t *data, size_t len)
{
    if (!s_crc32_tab_inited) crc32_init_table();
    uint32_t crc = crc_state;
    for (size_t i = 0; i < len; i++) {
        crc = s_crc32_tab[(crc ^ (uint32_t)data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

uint32_t epm_crc32_final(uint32_t crc_state)
{
    return ~crc_state;
}

uint32_t epm_crc32(const uint8_t *data, size_t len)
{
    if (!data || len == 0U) return 0U;
    return epm_crc32_final(epm_crc32_update(EPM_CRC32_INIT, data, len));
}

/* ============================================================================
 * Path normalization (relative, rejects "..", determines nand vs sd)
 * ============================================================================ */

typedef enum {
    EPM_STOR_NAND = 0,
    EPM_STOR_SD   = 1,
} epm_stor_kind_t;

static bool normalize_rel_path(const char *raw, char *out, size_t out_cap,
                               epm_stor_kind_t *out_stor)
{
    if (!raw || !out || out_cap < 2U) return false;

    const char *p = raw;
    size_t used = 0;
    bool first_comp = true;
    epm_stor_kind_t stor = EPM_STOR_NAND;
    out[0] = '\0';

    while (*p != '\0') {
        while (*p == '/' || *p == '\\') p++;
        if (*p == '\0') break;

        const char *end = p;
        while (*end != '\0' && *end != '/' && *end != '\\') end++;
        size_t slen = (size_t)(end - p);

        if (slen == 2U && p[0] == '.' && p[1] == '.') {
            return false; /* Reject path traversal */
        }
        if (!(slen == 1U && p[0] == '.')) {
            if (first_comp) {
                if (slen == 2U && p[0] == 's' && p[1] == 'd') {
                    stor = EPM_STOR_SD;
                }
                first_comp = false;
            }
            if (used + (used > 0U ? 1U : 0U) + slen >= out_cap) {
                return false;
            }
            if (used > 0U) out[used++] = '/';
            memcpy(out + used, p, slen);
            used += slen;
            out[used] = '\0';
        }
        p = end;
    }

    /* Strip optional "mnt/epass-data" alias prefix for NAND convenience */
    if (stor == EPM_STOR_NAND) {
        if (strcmp(out, "mnt/epass-data") == 0) {
            out[0] = '\0';
        } else if (strncmp(out, "mnt/epass-data/", 15) == 0) {
            size_t rem = strlen(out + 15);
            memmove(out, out + 15, rem + 1U);
        }
    }

    if (out_stor) *out_stor = stor;
    return true;
}

static bool is_storage_root(const char *norm_rel)
{
    return (!norm_rel || norm_rel[0] == '\0' || strcmp(norm_rel, "sd") == 0);
}

static bool check_desire_storage(epm_stor_kind_t actual, const char *desire,
                                 char *err_buf, size_t err_cap)
{
    if (!desire || desire[0] == '\0') return true;
    epm_stor_kind_t want;
    if (strcmp(desire, "nand") == 0) {
        want = EPM_STOR_NAND;
    } else if (strcmp(desire, "sd") == 0) {
        want = EPM_STOR_SD;
    } else {
        snprintf(err_buf, err_cap, "invalid desire_storage: %s", desire);
        return false;
    }
    if (want != actual) {
        snprintf(err_buf, err_cap, "desire_storage=%s but path is on %s",
                 desire, actual == EPM_STOR_SD ? "sd" : "nand");
        return false;
    }
    return true;
}

static bool validate_perm_octal(const char *perm)
{
    if (!perm || perm[0] == '\0') return true;
    char *end = NULL;
    unsigned long v = strtoul(perm, &end, 8);
    return (end != perm && *end == '\0' && v <= 07777UL);
}

static bool parse_u64_dec(const char *s, uint64_t *out)
{
    if (!s || s[0] == '\0' || !out) return false;
    uint64_t acc = 0;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        acc = acc * 10ULL + (uint64_t)(*p - '0');
    }
    *out = acc;
    return true;
}

/* ============================================================================
 * KV encoding/decoding (wire format matches usb_aio_handler/protocol.c)
 * ============================================================================ */

typedef struct {
    const char *key;
    const char *val;
} epm_kv_out_t;

typedef struct {
    char *key;
    char *val;
} epm_kv_in_t;

static void kv_in_free(epm_kv_in_t *kvs, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        free(kvs[i].key);
        free(kvs[i].val);
        kvs[i].key = NULL;
        kvs[i].val = NULL;
    }
}

static bool kv_decode(const uint8_t *data, size_t size,
                      epm_kv_in_t *out_kvs, size_t max_kvs, size_t *out_count)
{
    if (!data || !out_kvs || !out_count || size < 2U) return false;
    uint16_t count = rd_le16(data);
    if (count > max_kvs || count > EPM_MAX_KV) return false;

    size_t off = 2U;
    for (uint16_t i = 0; i < count; i++) {
        if (off + 4U > size) {
            kv_in_free(out_kvs, i);
            return false;
        }
        uint16_t klen = rd_le16(data + off);
        uint16_t vlen = rd_le16(data + off + 2U);
        off += 4U;
        if (off + (size_t)klen + (size_t)vlen > size) {
            kv_in_free(out_kvs, i);
            return false;
        }
        out_kvs[i].key = (char *)malloc((size_t)klen + 1U);
        out_kvs[i].val = (char *)malloc((size_t)vlen + 1U);
        if (!out_kvs[i].key || !out_kvs[i].val) {
            kv_in_free(out_kvs, i + 1U);
            return false;
        }
        if (klen > 0U) memcpy(out_kvs[i].key, data + off, klen);
        out_kvs[i].key[klen] = '\0';
        off += klen;
        if (vlen > 0U) memcpy(out_kvs[i].val, data + off, vlen);
        out_kvs[i].val[vlen] = '\0';
        off += vlen;
    }
    if (off != size) {
        kv_in_free(out_kvs, count);
        return false;
    }
    *out_count = count;
    return true;
}

static const char *kv_get(const epm_kv_in_t *kvs, size_t count, const char *key)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(kvs[i].key, key) == 0) return kvs[i].val;
    }
    return NULL;
}

static bool kv_encode(const epm_kv_out_t *kvs, size_t count,
                      uint8_t **out_buf, size_t *out_len)
{
    if (!out_buf || !out_len || count > EPM_MAX_KV) return false;
    size_t total = 2U;
    for (size_t i = 0; i < count; i++) {
        size_t kl = kvs[i].key ? strlen(kvs[i].key) : 0U;
        size_t vl = kvs[i].val ? strlen(kvs[i].val) : 0U;
        if (kl > 0xFFFFU || vl > 0xFFFFU) return false;
        total += 4U + kl + vl;
    }
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return false;

    wr_le16(buf, (uint16_t)count);
    size_t off = 2U;
    for (size_t i = 0; i < count; i++) {
        size_t kl = kvs[i].key ? strlen(kvs[i].key) : 0U;
        size_t vl = kvs[i].val ? strlen(kvs[i].val) : 0U;
        wr_le16(buf + off, (uint16_t)kl);
        wr_le16(buf + off + 2U, (uint16_t)vl);
        off += 4U;
        if (kl > 0U) { memcpy(buf + off, kvs[i].key, kl); off += kl; }
        if (vl > 0U) { memcpy(buf + off, kvs[i].val, vl); off += vl; }
    }
    *out_buf = buf;
    *out_len = total;
    return true;
}

/* ============================================================================
 * Frame TX helpers (never send trailing ZLP per PROTOCOL.md §9.1)
 * ============================================================================ */

static void fill_header(uint8_t hdr[EPM_HEADER_SIZE], uint16_t type, uint32_t req_id,
                        uint32_t payload_len, uint32_t payload_crc)
{
    wr_le32(hdr + 0,  EPM_MAGIC);
    wr_le16(hdr + 4,  EPM_VERSION);
    wr_le16(hdr + 6,  type);
    wr_le32(hdr + 8,  0U);
    wr_le32(hdr + 12, req_id);
    wr_le32(hdr + 16, payload_len);
    wr_le32(hdr + 20, payload_crc);
}

static int send_header(epm_responder_t *r, uint16_t type, uint32_t req_id,
                       uint32_t payload_len, uint32_t payload_crc)
{
    uint8_t hdr[EPM_HEADER_SIZE];
    fill_header(hdr, type, req_id, payload_len, payload_crc);
    return r->tx_fn ? r->tx_fn(r->tx_ctx, hdr, EPM_HEADER_SIZE) : -1;
}

static int send_frame(epm_responder_t *r, uint16_t type, uint32_t req_id,
                      const uint8_t *payload, uint32_t payload_len)
{
    if (!r->tx_fn) return -1;
    uint32_t crc = (payload_len > 0U && payload) ? epm_crc32(payload, payload_len) : 0U;
    if (payload_len == 0U || !payload) {
        return send_header(r, type, req_id, 0U, 0U);
    }
    /* Coalesce 24B header + payload into one Bulk IN transfer to halve USB round-trips */
    if (payload_len <= EPM_COALESCE_TX_MAX) {
        uint8_t *pkt = (uint8_t *)malloc(EPM_HEADER_SIZE + (size_t)payload_len);
        if (pkt) {
            fill_header(pkt, type, req_id, payload_len, crc);
            memcpy(pkt + EPM_HEADER_SIZE, payload, payload_len);
            int rc = r->tx_fn(r->tx_ctx, pkt, EPM_HEADER_SIZE + payload_len);
            free(pkt);
            return rc;
        }
    }
    if (send_header(r, type, req_id, payload_len, crc) != 0) return -1;
    return r->tx_fn(r->tx_ctx, payload, payload_len);
}

static void send_kv(epm_responder_t *r, uint16_t type, uint32_t req_id,
                    const epm_kv_out_t *kvs, size_t count)
{
    uint8_t *payload = NULL;
    size_t plen = 0;
    if (!kv_encode(kvs, count, &payload, &plen)) return;
    (void)send_frame(r, type, req_id, payload, (uint32_t)plen);
    free(payload);
}

static void send_error(epm_responder_t *r, uint32_t req_id, const char *msg)
{
    epm_kv_out_t kv = { "message", msg ? msg : "error" };
    send_kv(r, EPM_MSG_ERROR, req_id, &kv, 1U);
}

static void send_status_ok(epm_responder_t *r, uint32_t req_id)
{
    epm_kv_out_t kv = { "status", "ok" };
    send_kv(r, EPM_MSG_STATUS, req_id, &kv, 1U);
}

/* ============================================================================
 * Upload session management
 * ============================================================================ */

static epm_upload_session_t *find_upload(epm_responder_t *r, uint32_t tid)
{
    for (size_t i = 0; i < EPM_MAX_UPLOAD_SESS; i++) {
        if (r->uploads[i].used && r->uploads[i].transfer_id == tid) {
            return &r->uploads[i];
        }
    }
    return NULL;
}

static epm_upload_session_t *alloc_upload(epm_responder_t *r)
{
    for (size_t i = 0; i < EPM_MAX_UPLOAD_SESS; i++) {
        if (!r->uploads[i].used) {
            memset(&r->uploads[i], 0, sizeof(r->uploads[i]));
            r->uploads[i].used = true;
            return &r->uploads[i];
        }
    }
    return NULL;
}

static void abort_upload_slot(epm_responder_t *r, epm_upload_session_t *s)
{
    if (!s || !s->used) return;
    if (s->fh && r->stor.close_write) {
        (void)r->stor.close_write(r->stor.sctx, s->fh);
        s->fh = NULL;
    }
    if (s->temp_rel[0] && r->stor.unlink_file) {
        r->stor.unlink_file(r->stor.sctx, s->temp_rel);
    }
    memset(s, 0, sizeof(*s));
}

static void abort_all_uploads(epm_responder_t *r)
{
    for (size_t i = 0; i < EPM_MAX_UPLOAD_SESS; i++) {
        abort_upload_slot(r, &r->uploads[i]);
    }
}

/* ============================================================================
 * Message handlers
 * ============================================================================ */

static void handle_hello(epm_responder_t *r, uint32_t req_id)
{
    epm_kv_out_t kvs[2] = {
        { "service", "usb_responder" },
        { "version", "1" },
    };
    send_kv(r, EPM_MSG_STATUS, req_id, kvs, 2U);
}

static void handle_devinfo(epm_responder_t *r, uint32_t req_id)
{
    epm_storage_info_t si;
    memset(&si, 0, sizeof(si));
    if (r->stor.get_info) {
        r->stor.get_info(r->stor.sctx, &si);
    }

    char sd_mounted_buf[4];
    char nand_tot_buf[32], nand_free_buf[32];
    char sd_tot_buf[32], sd_free_buf[32];
    snprintf(sd_mounted_buf, sizeof(sd_mounted_buf), "%u", si.sd_mounted ? 1U : 0U);
    snprintf(nand_tot_buf,   sizeof(nand_tot_buf),   "%llu", (unsigned long long)si.nand_total_bytes);
    snprintf(nand_free_buf,  sizeof(nand_free_buf),  "%llu", (unsigned long long)si.nand_free_bytes);
    snprintf(sd_tot_buf,     sizeof(sd_tot_buf),     "%llu", (unsigned long long)si.sd_total_bytes);
    snprintf(sd_free_buf,    sizeof(sd_free_buf),    "%llu", (unsigned long long)si.sd_free_bytes);

    const char *model_str = "ArkEPass F1C200s v0.6";
    const char *screen_str = "360x640";
    char disp_buf[48] = "360x640 (suniv)";
#ifndef EPASS_HOST_TEST
    const syscfg_data_t *scfg = vfs_get_syscfg();
    if (scfg) {
        if (scfg->board_rev == EPASS_BOARD_REV_B0_1) {
            model_str = "ArkEPass B0.1 (10\" 800x1280)";
            screen_str = "800x1280";
        }
        snprintf(disp_buf, sizeof(disp_buf), "%s rev=%u scr=%u",
                 screen_str, (unsigned)scfg->board_rev, (unsigned)scfg->screen_type);
    }
#endif

#ifndef EPASS_VERSION_STR
#define EPASS_VERSION_STR "1.3.1"
#endif
    epm_kv_out_t kvs[13] = {
        { "model",            model_str },
        { "kernel",           "FreeRTOS 11.3.3" },
        { "rootfs",           "NAME=\"ArkEPass RTOS\"\nVERSION=\"RTOS-" EPASS_VERSION_STR "\"\nID=epass-rtos\n" },
        { "app",              "ArkEPass-RTOS-" EPASS_VERSION_STR },
        { "sd_mounted",       sd_mounted_buf },
        { "nand_total_bytes", nand_tot_buf },
        { "nand_free_bytes",  nand_free_buf },
        { "sd_total_bytes",   sd_tot_buf },
        { "sd_free_bytes",    sd_free_buf },
        { "platform",         "suniv-freertos" },
        { "arch",             "armv5tejl" },
        { "screen",           screen_str },
        { "display",          disp_buf },
    };
    send_kv(r, EPM_MSG_DEVINFO, req_id, kvs, 13U);
}

typedef struct {
    char  *buf;
    size_t used;
    size_t cap;
    bool   oom;
} line_acc_t;

static void line_acc_append(line_acc_t *a, const char *name)
{
    if (a->oom || !name || name[0] == '\0') return;
    size_t nlen = strlen(name);
    size_t need = a->used + (a->used > 0U ? 1U : 0U) + nlen + 1U;
    if (need > a->cap) {
        size_t ncap = a->cap ? a->cap : 256U;
        while (ncap < need) ncap *= 2U;
        char *nb = (char *)realloc(a->buf, ncap);
        if (!nb) { a->oom = true; return; }
        a->buf = nb;
        a->cap = ncap;
    }
    if (a->used > 0U) a->buf[a->used++] = '\n';
    memcpy(a->buf + a->used, name, nlen);
    a->used += nlen;
    a->buf[a->used] = '\0';
}

typedef struct {
    line_acc_t files;
    line_acc_t dirs;
} list_ctx_t;

static void on_list_entry(void *uctx, const char *name, bool is_dir)
{
    list_ctx_t *lc = (list_ctx_t *)uctx;
    if (is_dir) line_acc_append(&lc->dirs, name);
    else        line_acc_append(&lc->files, name);
}

static void handle_file_list(epm_responder_t *r, uint32_t req_id,
                             const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *raw_path = kv_get(kvs, kvc, "path");
    if (!raw_path) raw_path = ".";

    char norm[EPM_MAX_PATH_LEN];
    if (!normalize_rel_path(raw_path, norm, sizeof(norm), NULL)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid path");
        return;
    }
    kv_in_free(kvs, kvc);

    list_ctx_t lc;
    memset(&lc, 0, sizeof(lc));
    int rc = r->stor.list_dir ? r->stor.list_dir(r->stor.sctx, norm, on_list_entry, &lc) : -1;
    if (rc != 0 || lc.files.oom || lc.dirs.oom) {
        free(lc.files.buf);
        free(lc.dirs.buf);
        send_error(r, req_id, "list failed");
        return;
    }
    epm_kv_out_t out[2] = {
        { "files", lc.files.buf ? lc.files.buf : "" },
        { "dirs",  lc.dirs.buf  ? lc.dirs.buf  : "" },
    };
    send_kv(r, EPM_MSG_STATUS, req_id, out, 2U);
    free(lc.files.buf);
    free(lc.dirs.buf);
}

static void handle_file_stat(epm_responder_t *r, uint32_t req_id,
                             const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *raw_path = kv_get(kvs, kvc, "path");
    if (!raw_path) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "missing path");
        return;
    }
    char norm[EPM_MAX_PATH_LEN];
    if (!normalize_rel_path(raw_path, norm, sizeof(norm), NULL)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid path");
        return;
    }
    kv_in_free(kvs, kvc);

    epm_stat_t st;
    memset(&st, 0, sizeof(st));
    if (!r->stor.stat_path || r->stor.stat_path(r->stor.sctx, norm, &st) != 0) {
        send_error(r, req_id, "stat failed: not found");
        return;
    }

    char size_buf[32];
    snprintf(size_buf, sizeof(size_buf), "%llu", (unsigned long long)st.size);
    epm_kv_out_t out[4] = {
        { "owner", "0:0" },
        { "perm",  st.is_dir ? "0755" : "0644" },
        { "size",  size_buf },
        { "type",  st.is_dir ? "dir" : "file" },
    };
    send_kv(r, EPM_MSG_STATUS, req_id, out, 4U);
}

static void handle_file_get(epm_responder_t *r, uint32_t req_id,
                            const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *raw_path   = kv_get(kvs, kvc, "path");
    const char *offset_str = kv_get(kvs, kvc, "offset");
    const char *length_str = kv_get(kvs, kvc, "length");
    if (!raw_path) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "missing path");
        return;
    }

    uint64_t offset = 0, length = 0;
    bool ranged = false;
    if (offset_str) {
        if (!parse_u64_dec(offset_str, &offset)) {
            kv_in_free(kvs, kvc);
            send_error(r, req_id, "invalid offset");
            return;
        }
        ranged = true;
    }
    if (length_str) {
        if (!parse_u64_dec(length_str, &length) || length > (8ULL * 1024ULL * 1024ULL)) {
            kv_in_free(kvs, kvc);
            send_error(r, req_id, "invalid length");
            return;
        }
        ranged = true;
    }

    char norm[EPM_MAX_PATH_LEN];
    if (!normalize_rel_path(raw_path, norm, sizeof(norm), NULL)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid path");
        return;
    }
    kv_in_free(kvs, kvc);

    if (!r->stor.open_read || !r->stor.read_at || !r->stor.close_read) {
        send_error(r, req_id, "read unsupported");
        return;
    }

    uint64_t file_size = 0;
    void *fh = r->stor.open_read(r->stor.sctx, norm, &file_size);
    if (!fh) {
        send_error(r, req_id, "read file failed: open failed");
        return;
    }

    uint64_t send_size = 0;
    if (ranged) {
        uint64_t remain = (offset < file_size) ? (file_size - offset) : 0ULL;
        send_size = (length > 0ULL) ? length : (8ULL * 1024ULL * 1024ULL);
        if (send_size > remain) send_size = remain;
    } else {
        if (file_size > (8ULL * 1024ULL * 1024ULL)) {
            r->stor.close_read(r->stor.sctx, fh);
            send_error(r, req_id, "file too large, use ranged FILE_GET");
            return;
        }
        send_size = file_size;
    }

    /* Fast single-pass path for configs, JSONs & thumbnails (<= 128 KiB):
     * ONE storage read + RAM CRC32 + ONE coalesced USB Bulk IN transfer! */
    if (send_size <= EPM_FAST_GET_MAX) {
        uint8_t *pkt = (uint8_t *)malloc(EPM_HEADER_SIZE + (size_t)send_size);
        if (pkt) {
            uint8_t *body = pkt + EPM_HEADER_SIZE;
            for (uint64_t done = 0; done < send_size; ) {
                uint32_t chunk = (uint32_t)(send_size - done);
                int got = r->stor.read_at(r->stor.sctx, fh, offset + done, body + done, chunk);
                if (got <= 0) {
                    free(pkt);
                    r->stor.close_read(r->stor.sctx, fh);
                    send_error(r, req_id, "read file failed");
                    return;
                }
                done += (uint32_t)got;
            }
            uint32_t final_crc = (send_size > 0ULL) ? epm_crc32(body, (size_t)send_size) : 0U;
            fill_header(pkt, EPM_MSG_FILE_GET, req_id, (uint32_t)send_size, final_crc);
            if (r->tx_fn) {
                (void)r->tx_fn(r->tx_ctx, pkt, EPM_HEADER_SIZE + (uint32_t)send_size);
            }
            free(pkt);
            r->stor.close_read(r->stor.sctx, fh);
            return;
        }
    }

    uint8_t *io = (uint8_t *)malloc(EPM_IO_CHUNK_BYTES);
    if (!io) {
        r->stor.close_read(r->stor.sctx, fh);
        send_error(r, req_id, "oom");
        return;
    }

    /* Pass 1: streaming CRC32 calculation */
    uint32_t crc_state = EPM_CRC32_INIT;
    for (uint64_t done = 0; done < send_size; ) {
        uint32_t chunk = (send_size - done > EPM_IO_CHUNK_BYTES)
            ? EPM_IO_CHUNK_BYTES : (uint32_t)(send_size - done);
        int got = r->stor.read_at(r->stor.sctx, fh, offset + done, io, chunk);
        if (got != (int)chunk) {
            free(io);
            r->stor.close_read(r->stor.sctx, fh);
            send_error(r, req_id, "read file failed");
            return;
        }
        crc_state = epm_crc32_update(crc_state, io, chunk);
        done += chunk;
    }
    uint32_t final_crc = (send_size > 0ULL) ? epm_crc32_final(crc_state) : 0U;

    /* Pass 2: transmit header then exact send_size bytes (no trailing ZLP) */
    int tx_ok = send_header(r, EPM_MSG_FILE_GET, req_id, (uint32_t)send_size, final_crc);
    for (uint64_t done = 0; tx_ok == 0 && done < send_size; ) {
        uint32_t chunk = (send_size - done > EPM_IO_CHUNK_BYTES)
            ? EPM_IO_CHUNK_BYTES : (uint32_t)(send_size - done);
        int got = r->stor.read_at(r->stor.sctx, fh, offset + done, io, chunk);
        if (got < (int)chunk) {
            memset(io + (got > 0 ? got : 0), 0, chunk - (uint32_t)(got > 0 ? got : 0));
        }
        tx_ok = r->tx_fn(r->tx_ctx, io, chunk);
        done += chunk;
    }

    free(io);
    r->stor.close_read(r->stor.sctx, fh);
}

static void handle_file_put_begin(epm_responder_t *r, uint32_t req_id,
                                  const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *raw_path = kv_get(kvs, kvc, "path");
    const char *desire   = kv_get(kvs, kvc, "desire_storage");
    const char *perm     = kv_get(kvs, kvc, "perm");
    if (!raw_path) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "missing path");
        return;
    }
    if (!validate_perm_octal(perm)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid perm");
        return;
    }

    char norm[EPM_MAX_PATH_LEN];
    epm_stor_kind_t stor = EPM_STOR_NAND;
    if (!normalize_rel_path(raw_path, norm, sizeof(norm), &stor) || is_storage_root(norm)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid path");
        return;
    }
    char err[128];
    if (!check_desire_storage(stor, desire, err, sizeof(err))) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, err);
        return;
    }
    kv_in_free(kvs, kvc);

    epm_upload_session_t *existing = find_upload(r, req_id);
    if (existing) abort_upload_slot(r, existing);

    epm_upload_session_t *s = alloc_upload(r);
    if (!s) {
        send_error(r, req_id, "no free upload session");
        return;
    }
    snprintf(s->final_rel, sizeof(s->final_rel), "%s", norm);
    snprintf(s->temp_rel,  sizeof(s->temp_rel),  "%s.part", norm);

    if (!r->stor.open_write) {
        s->used = false;
        send_error(r, req_id, "write unsupported");
        return;
    }
    s->fh = r->stor.open_write(r->stor.sctx, s->temp_rel);
    if (!s->fh) {
        memset(s, 0, sizeof(*s));
        send_error(r, req_id, "begin upload failed: open failed");
        return;
    }
    s->transfer_id = req_id;
    s->bytes_written = 0;
    note_storage_mutation(r);

    epm_kv_out_t out[2] = {
        { "status",      "ok" },
        { "transfer_id", "request_id" },
    };
    send_kv(r, EPM_MSG_STATUS, req_id, out, 2U);
}

static void handle_file_put_chunk(epm_responder_t *r, uint32_t req_id,
                                  const uint8_t *payload, uint32_t plen)
{
    uint32_t tid = req_id;
    const uint8_t *chunk = payload;
    uint32_t clen = plen;
    if (clen >= 4U) {
        tid = rd_le32(chunk);
        chunk += 4U;
        clen -= 4U;
    }
    epm_upload_session_t *s = find_upload(r, tid);
    if (!s || !s->fh) {
        send_error(r, req_id, "append upload failed: unknown upload session");
        return;
    }
    if (clen > 0U) {
        if (!r->stor.write_chunk ||
            r->stor.write_chunk(r->stor.sctx, s->fh, chunk, clen) != 0) {
            abort_upload_slot(r, s);
            send_error(r, req_id, "append upload failed: write error");
            return;
        }
        s->bytes_written += clen;
    }
    note_storage_mutation(r);
    send_status_ok(r, req_id);
}

static void handle_file_put_end(epm_responder_t *r, uint32_t req_id,
                                const uint8_t *payload, uint32_t plen)
{
    uint32_t tid = (plen >= 4U && payload) ? rd_le32(payload) : req_id;
    epm_upload_session_t *s = find_upload(r, tid);
    if (!s || !s->fh) {
        send_error(r, req_id, "finish upload failed: unknown upload session");
        return;
    }

    int close_rc = r->stor.close_write ? r->stor.close_write(r->stor.sctx, s->fh) : -1;
    s->fh = NULL;
    if (close_rc != 0) {
        abort_upload_slot(r, s);
        send_error(r, req_id, "finish upload failed: close failed");
        return;
    }

    int ren_rc = r->stor.rename_path
        ? r->stor.rename_path(r->stor.sctx, s->temp_rel, s->final_rel) : -1;
    if (ren_rc != 0) {
        if (r->stor.unlink_file) r->stor.unlink_file(r->stor.sctx, s->temp_rel);
        memset(s, 0, sizeof(*s));
        send_error(r, req_id, "finish upload failed: rename failed");
        return;
    }
    memset(s, 0, sizeof(*s));
    note_storage_mutation(r);
    r->dirty = true;
    if (r->dirty_cb && !epm_responder_has_active_upload(r)) r->dirty_cb(r->dirty_ctx);
    send_status_ok(r, req_id);
}

static void note_storage_mutation(epm_responder_t *r)
{
    if (!r) return;
    if (r->now_ms_fn) {
        r->last_mut_ms = r->now_ms_fn(r->now_ms_ctx);
    }
}

#ifndef EPASS_HOST_TEST
static FRESULT s_last_delete_fr = FR_OK;

static const char *fatfs_fr_name(FRESULT fr)
{
    switch (fr) {
        case FR_OK:              return "FR_OK";
        case FR_DISK_ERR:        return "FR_DISK_ERR";
        case FR_INT_ERR:         return "FR_INT_ERR";
        case FR_NOT_READY:       return "FR_NOT_READY";
        case FR_NO_FILE:         return "FR_NO_FILE";
        case FR_NO_PATH:         return "FR_NO_PATH";
        case FR_INVALID_NAME:    return "FR_INVALID_NAME";
        case FR_DENIED:          return "FR_DENIED";
        case FR_EXIST:           return "FR_EXIST";
        case FR_WRITE_PROTECTED: return "FR_WRITE_PROTECTED";
        case FR_LOCKED:          return "FR_LOCKED";
        case FR_NOT_ENOUGH_CORE: return "FR_NOT_ENOUGH_CORE";
        case FR_TOO_MANY_OPEN_FILES: return "FR_TOO_MANY_OPEN_FILES";
        default:                 return "FR_ERR";
    }
}
#endif

static void handle_file_delete(epm_responder_t *r, uint32_t req_id,
                               const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *raw_path = kv_get(kvs, kvc, "path");
    const char *desire   = kv_get(kvs, kvc, "desire_storage");
    if (!raw_path) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "missing path");
        return;
    }
    char norm[EPM_MAX_PATH_LEN];
    epm_stor_kind_t stor = EPM_STOR_NAND;
    if (!normalize_rel_path(raw_path, norm, sizeof(norm), &stor) || is_storage_root(norm)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "refusing to delete storage root");
        return;
    }
    char err[128];
    if (!check_desire_storage(stor, desire, err, sizeof(err))) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, err);
        return;
    }
    kv_in_free(kvs, kvc);

    note_storage_mutation(r);
    if (!r->stor.delete_path || r->stor.delete_path(r->stor.sctx, norm) != 0) {
        note_storage_mutation(r);
#ifndef EPASS_HOST_TEST
        char derr[96];
        snprintf(derr, sizeof(derr), "delete failed (%s=%d)",
                 fatfs_fr_name(s_last_delete_fr), (int)s_last_delete_fr);
        send_error(r, req_id, derr);
#else
        send_error(r, req_id, "delete failed");
#endif
        return;
    }
    note_storage_mutation(r);
    r->dirty = true;
    if (r->dirty_cb) r->dirty_cb(r->dirty_ctx);
    send_status_ok(r, req_id);
}

static void handle_file_rename(epm_responder_t *r, uint32_t req_id,
                               const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *from_raw = kv_get(kvs, kvc, "from");
    const char *to_raw   = kv_get(kvs, kvc, "to");
    const char *desire   = kv_get(kvs, kvc, "desire_storage");
    if (!from_raw || !to_raw) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "missing from or to");
        return;
    }
    char from_norm[EPM_MAX_PATH_LEN], to_norm[EPM_MAX_PATH_LEN];
    epm_stor_kind_t s1 = EPM_STOR_NAND, s2 = EPM_STOR_NAND;
    if (!normalize_rel_path(from_raw, from_norm, sizeof(from_norm), &s1) ||
        !normalize_rel_path(to_raw,   to_norm,   sizeof(to_norm),   &s2) ||
        is_storage_root(from_norm) || is_storage_root(to_norm)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid rename path");
        return;
    }
    if (s1 != s2) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "cross-storage rename is not supported");
        return;
    }
    char err[128];
    if (!check_desire_storage(s1, desire, err, sizeof(err))) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, err);
        return;
    }
    kv_in_free(kvs, kvc);

    if (!r->stor.rename_path || r->stor.rename_path(r->stor.sctx, from_norm, to_norm) != 0) {
        send_error(r, req_id, "rename failed");
        return;
    }
    note_storage_mutation(r);
    r->dirty = true;
    if (r->dirty_cb) r->dirty_cb(r->dirty_ctx);
    send_status_ok(r, req_id);
}

static void handle_file_mkdir(epm_responder_t *r, uint32_t req_id,
                              const uint8_t *payload, uint32_t plen)
{
    epm_kv_in_t kvs[EPM_MAX_KV] = {0};
    size_t kvc = 0;
    if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
        send_error(r, req_id, "invalid kv payload");
        return;
    }
    const char *raw_path = kv_get(kvs, kvc, "path");
    const char *par_val  = kv_get(kvs, kvc, "parents");
    const char *desire   = kv_get(kvs, kvc, "desire_storage");
    if (!raw_path) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "missing path");
        return;
    }
    bool parents = (par_val &&
                    (strcmp(par_val, "1") == 0 ||
                     strcasecmp(par_val, "true") == 0 ||
                     strcasecmp(par_val, "yes") == 0));

    char norm[EPM_MAX_PATH_LEN];
    epm_stor_kind_t stor = EPM_STOR_NAND;
    if (!normalize_rel_path(raw_path, norm, sizeof(norm), &stor)) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, "invalid path");
        return;
    }
    char err[128];
    if (!check_desire_storage(stor, desire, err, sizeof(err))) {
        kv_in_free(kvs, kvc);
        send_error(r, req_id, err);
        return;
    }
    kv_in_free(kvs, kvc);

    if (is_storage_root(norm)) {
        if (parents) { send_status_ok(r, req_id); return; }
        send_error(r, req_id, "mkdir failed: exists");
        return;
    }

    if (!r->stor.mkdir_path || r->stor.mkdir_path(r->stor.sctx, norm, parents) != 0) {
        send_error(r, req_id, "mkdir failed");
        return;
    }
    /* Creating an empty directory cannot add a valid operator yet; avoid triggering
     * a catalog reload right before the host streams files into the new folder. */
    note_storage_mutation(r);
    send_status_ok(r, req_id);
}

static void handle_command_exec(epm_responder_t *r, uint32_t req_id,
                                const uint8_t *payload, uint32_t plen)
{
    if (!payload || plen < 16U) {
        send_error(r, req_id, "invalid command payload");
        return;
    }
    uint32_t max_stdout = rd_le32(payload + 4);
    uint32_t cmd_len    = rd_le32(payload + 12);
    if (16U + cmd_len != plen) {
        send_error(r, req_id, "invalid command payload");
        return;
    }
    char *cmd = (char *)malloc((size_t)cmd_len + 1U);
    if (!cmd) {
        send_error(r, req_id, "oom");
        return;
    }
    if (cmd_len > 0U) memcpy(cmd, payload + 16U, cmd_len);
    cmd[cmd_len] = '\0';

    size_t out_cap = (max_stdout > 0U && max_stdout < 16384U) ? max_stdout : 8192U;
    char *out_buf = (char *)malloc(out_cap + 1U);
    if (!out_buf) {
        free(cmd);
        send_error(r, req_id, "oom");
        return;
    }
    size_t out_len = 0;
    uint64_t t0 = r->now_ms_fn ? r->now_ms_fn(r->now_ms_ctx) : 0ULL;
    int exit_code = 0;
    if (r->exec_fn) {
        exit_code = r->exec_fn(r->exec_ctx, cmd, out_buf, out_cap, &out_len);
    } else {
        out_len = (size_t)snprintf(out_buf, out_cap, "exec unavailable\n");
        exit_code = 127;
    }
    uint64_t t1 = r->now_ms_fn ? r->now_ms_fn(r->now_ms_ctx) : t0;
    free(cmd);

    size_t resp_len = 20U + out_len;
    uint8_t *resp = (uint8_t *)malloc(resp_len);
    if (!resp) {
        free(out_buf);
        send_error(r, req_id, "oom");
        return;
    }
    wr_le32(resp + 0,  (uint32_t)exit_code);
    resp[4] = 0U; /* timed_out */
    resp[5] = 0U; resp[6] = 0U; resp[7] = 0U;
    wr_le32(resp + 8,  (uint32_t)(t1 >= t0 ? (t1 - t0) : 0ULL));
    wr_le32(resp + 12, (uint32_t)out_len);
    wr_le32(resp + 16, 0U); /* stderr_len */
    if (out_len > 0U) memcpy(resp + 20U, out_buf, out_len);

    (void)send_frame(r, EPM_MSG_COMMAND_RESULT, req_id, resp, (uint32_t)resp_len);
    free(resp);
    free(out_buf);
}

static void handle_screen_frame(epm_responder_t *r, uint32_t req_id,
                                const uint8_t *payload, uint32_t plen)
{
    uint32_t max_w = EPM_SCREEN_DEF_W;
    uint32_t max_h = EPM_SCREEN_DEF_H;

    if (payload && plen > 0U) {
        epm_kv_in_t kvs[EPM_MAX_KV];
        size_t kvc = 0;
        if (!kv_decode(payload, plen, kvs, EPM_MAX_KV, &kvc)) {
            send_error(r, req_id, "invalid screen_frame payload");
            return;
        }
        const char *ws = kv_get(kvs, kvc, "max_w");
        const char *hs = kv_get(kvs, kvc, "max_h");
        uint64_t val = 0;
        if (ws && parse_u64_dec(ws, &val) && val > 0ULL) {
            max_w = (val > EPM_SCREEN_MAX_W) ? EPM_SCREEN_MAX_W : (uint32_t)val;
        }
        if (hs && parse_u64_dec(hs, &val) && val > 0ULL) {
            max_h = (val > EPM_SCREEN_MAX_H) ? EPM_SCREEN_MAX_H : (uint32_t)val;
        }
        kv_in_free(kvs, kvc);
    }

    if (max_w < EPM_SCREEN_MIN_DIM) max_w = EPM_SCREEN_MIN_DIM;
    if (max_h < EPM_SCREEN_MIN_DIM) max_h = EPM_SCREEN_MIN_DIM;
    if (max_w > EPM_SCREEN_MAX_W) max_w = EPM_SCREEN_MAX_W;
    if (max_h > EPM_SCREEN_MAX_H) max_h = EPM_SCREEN_MAX_H;

    size_t need = EPM_SCREEN_HDR_SIZE + (size_t)max_w * (size_t)max_h * 2U;
    if (r->frame_buf_cap < need) {
        uint8_t *nb = (uint8_t *)realloc(r->frame_buf, need);
        if (!nb) {
            send_error(r, req_id, "oom");
            return;
        }
        r->frame_buf = nb;
        r->frame_buf_cap = need;
    }

    uint32_t out_w = 0, out_h = 0;
    int rc = -1;
    if (r->frame_fn) {
        rc = r->frame_fn(r->frame_ctx,
                         r->frame_buf + EPM_SCREEN_HDR_SIZE,
                         r->frame_buf_cap - EPM_SCREEN_HDR_SIZE,
                         max_w, max_h, &out_w, &out_h);
    }
#ifndef EPASS_HOST_TEST
    else {
        rc = screenshot_capture_rgb565_scaled(r->frame_buf + EPM_SCREEN_HDR_SIZE,
                                              r->frame_buf_cap - EPM_SCREEN_HDR_SIZE,
                                              max_w, max_h, &out_w, &out_h);
    }
#endif
    if (rc != 0 || out_w == 0U || out_h == 0U ||
        out_w > max_w || out_h > max_h ||
        (size_t)out_w * (size_t)out_h * 2U > r->frame_buf_cap - EPM_SCREEN_HDR_SIZE) {
        send_error(r, req_id, "screen_frame capture failed");
        return;
    }

    uint32_t seq = ++r->frame_seq;
    wr_le16(r->frame_buf + 0, (uint16_t)out_w);
    wr_le16(r->frame_buf + 2, (uint16_t)out_h);
    wr_le16(r->frame_buf + 4, EPM_SCREEN_FMT_RGB565);
    wr_le16(r->frame_buf + 6, 0U);
    wr_le32(r->frame_buf + 8, seq);

    uint32_t total_payload = (uint32_t)(EPM_SCREEN_HDR_SIZE + (size_t)out_w * (size_t)out_h * 2U);
    /* Pure in-RAM read-only frame capture: never touch storage mutation / dirty_cb! */
    (void)send_frame(r, EPM_MSG_SCREEN_FRAME, req_id, r->frame_buf, total_payload);
}

static void dispatch_frame(epm_responder_t *r, uint16_t type, uint32_t req_id,
                           const uint8_t *payload, uint32_t plen)
{
    switch ((epm_msg_type_t)type) {
    case EPM_MSG_HELLO:          handle_hello(r, req_id); break;
    case EPM_MSG_DEVINFO:        handle_devinfo(r, req_id); break;
    case EPM_MSG_SCREEN_FRAME:   handle_screen_frame(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_LIST:      handle_file_list(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_STAT:      handle_file_stat(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_GET:       handle_file_get(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_PUT_BEGIN: handle_file_put_begin(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_PUT_CHUNK: handle_file_put_chunk(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_PUT_END:   handle_file_put_end(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_DELETE:    handle_file_delete(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_RENAME:    handle_file_rename(r, req_id, payload, plen); break;
    case EPM_MSG_FILE_MKDIR:     handle_file_mkdir(r, req_id, payload, plen); break;
    case EPM_MSG_COMMAND_EXEC:   handle_command_exec(r, req_id, payload, plen); break;
    default:
        send_error(r, req_id, "unsupported message type");
        break;
    }
}

/* ============================================================================
 * Stream RX accumulator with magic self-resync
 * ============================================================================ */

static const uint8_t EPM_MAGIC_LE[4] = { 0x53, 0x41, 0x50, 0x45 };

static void rx_resync_to_magic(epm_responder_t *r)
{
    if (r->rx_size <= 1U) {
        r->rx_size = 0U;
        return;
    }
    for (size_t i = 1U; i + 4U <= r->rx_size; i++) {
        if (memcmp(r->rx_buf + i, EPM_MAGIC_LE, 4U) == 0) {
            memmove(r->rx_buf, r->rx_buf + i, r->rx_size - i);
            r->rx_size -= i;
            return;
        }
    }
    size_t keep = (r->rx_size < 3U) ? (r->rx_size - 1U) : 3U;
    memmove(r->rx_buf, r->rx_buf + (r->rx_size - keep), keep);
    r->rx_size = keep;
}

static bool rx_append(epm_responder_t *r, const uint8_t *data, uint32_t len)
{
    size_t need = r->rx_size + (size_t)len;
    if (need > EPM_HEADER_SIZE + EPM_MAX_RX_PAYLOAD) {
        r->rx_size = 0U;
        if ((size_t)len > EPM_HEADER_SIZE + EPM_MAX_RX_PAYLOAD) return false;
        need = len;
    }
    if (need > r->rx_cap) {
        size_t ncap = r->rx_cap ? r->rx_cap : 4096U;
        while (ncap < need) ncap *= 2U;
        uint8_t *nb = (uint8_t *)realloc(r->rx_buf, ncap);
        if (!nb) return false;
        r->rx_buf = nb;
        r->rx_cap = ncap;
    }
    memcpy(r->rx_buf + r->rx_size, data, len);
    r->rx_size += len;
    return true;
}

void epm_responder_init(epm_responder_t *r,
                        const epm_storage_ops_t *stor,
                        epm_tx_fn_t tx_fn, void *tx_ctx,
                        epm_dirty_cb_t dirty_cb, void *dirty_ctx,
                        epm_exec_fn_t exec_fn, void *exec_ctx,
                        epm_now_ms_fn_t now_ms_fn, void *now_ms_ctx)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
    if (stor) r->stor = *stor;
    r->tx_fn      = tx_fn;
    r->tx_ctx     = tx_ctx;
    r->dirty_cb   = dirty_cb;
    r->dirty_ctx  = dirty_ctx;
    r->exec_fn    = exec_fn;
    r->exec_ctx   = exec_ctx;
    r->now_ms_fn  = now_ms_fn;
    r->now_ms_ctx = now_ms_ctx;
}

static void rx_maybe_shrink(epm_responder_t *r)
{
    if (!r || r->rx_size != 0U || r->rx_cap <= EPM_RX_SHRINK_THRESH) return;
    uint8_t *nb = (uint8_t *)realloc(r->rx_buf, EPM_RX_BASE_CAP);
    if (nb) {
        r->rx_buf = nb;
        r->rx_cap = EPM_RX_BASE_CAP;
    } else {
        free(r->rx_buf);
        r->rx_buf = NULL;
        r->rx_cap = 0U;
    }
}

void epm_responder_reset(epm_responder_t *r)
{
    if (!r) return;
    abort_all_uploads(r);
    r->rx_size = 0U;
    r->rx_last_ms = 0ULL;
    rx_maybe_shrink(r);
}

void epm_responder_set_screen_frame_cb(epm_responder_t *r,
                                       epm_screen_frame_fn_t fn, void *ctx)
{
    if (!r) return;
    r->frame_fn = fn;
    r->frame_ctx = ctx;
}

void epm_responder_deinit(epm_responder_t *r)
{
    if (!r) return;
    epm_responder_reset(r);
    free(r->rx_buf);
    r->rx_buf = NULL;
    r->rx_cap = 0U;
    free(r->frame_buf);
    r->frame_buf = NULL;
    r->frame_buf_cap = 0U;
}

bool epm_responder_has_active_upload(const epm_responder_t *r)
{
    if (!r) return false;
    for (size_t i = 0; i < EPM_MAX_UPLOAD_SESS; i++) {
        if (r->uploads[i].used) return true;
    }
    return false;
}

bool epm_responder_is_busy(const epm_responder_t *r)
{
    if (!r) return false;
    if (r->busy || epm_responder_has_active_upload(r)) return true;
    if (r->last_mut_ms > 0ULL && r->now_ms_fn) {
        uint64_t now = r->now_ms_fn(r->now_ms_ctx);
        if (now >= r->last_mut_ms && (now - r->last_mut_ms) < EPM_MUT_QUIET_MS) {
            return true;
        }
    }
    return false;
}

uint32_t epm_responder_next_rx_size(const epm_responder_t *r, uint32_t max_buf, uint32_t ep_mps)
{
    if (ep_mps == 0U) ep_mps = 64U;
    if (max_buf < ep_mps) return max_buf;
    if (!r || !r->rx_buf || r->rx_size < EPM_HEADER_SIZE) {
        return ep_mps;
    }
    uint32_t magic   = rd_le32(r->rx_buf + 0);
    uint16_t version = rd_le16(r->rx_buf + 4);
    uint32_t plen    = rd_le32(r->rx_buf + 16);
    if (magic != EPM_MAGIC || version != EPM_VERSION || plen > EPM_MAX_RX_PAYLOAD) {
        return ep_mps;
    }
    size_t total = EPM_HEADER_SIZE + (size_t)plen;
    if (r->rx_size >= total) {
        return ep_mps;
    }
    size_t rem = total - r->rx_size;
    return (rem > (size_t)max_buf) ? max_buf : (uint32_t)rem;
}

void epm_responder_on_rx(epm_responder_t *r, const uint8_t *data, uint32_t len)
{
    if (!r || !data || len == 0U) return;

    if (r->now_ms_fn) {
        uint64_t now = r->now_ms_fn(r->now_ms_ctx);
        if (r->rx_size > 0U && r->rx_last_ms > 0ULL &&
            now >= r->rx_last_ms && (now - r->rx_last_ms) > EPM_RX_STALE_MS) {
            r->rx_size = 0U;
            rx_maybe_shrink(r);
        }
        r->rx_last_ms = now;
    }

    if (!rx_append(r, data, len)) return;

    while (r->rx_size >= EPM_HEADER_SIZE) {
        uint32_t magic   = rd_le32(r->rx_buf + 0);
        uint16_t version = rd_le16(r->rx_buf + 4);
        uint16_t type    = rd_le16(r->rx_buf + 6);
        uint32_t req_id  = rd_le32(r->rx_buf + 12);
        uint32_t plen    = rd_le32(r->rx_buf + 16);
        uint32_t crc_exp = rd_le32(r->rx_buf + 20);

        if (magic != EPM_MAGIC || version != EPM_VERSION || plen > EPM_MAX_RX_PAYLOAD) {
            rx_resync_to_magic(r);
            continue;
        }

        size_t total = EPM_HEADER_SIZE + (size_t)plen;
        if (r->rx_size < total) {
            break; /* Wait for more Bulk OUT packets */
        }

        const uint8_t *payload = r->rx_buf + EPM_HEADER_SIZE;
        uint32_t crc_got = (plen > 0U) ? epm_crc32(payload, plen) : 0U;
        if (crc_got != crc_exp) {
            rx_resync_to_magic(r);
            continue;
        }

        /* Zero-copy dispatch: avoids doubling peak heap usage on large upload chunks */
        r->busy = true;
        dispatch_frame(r, type, req_id, (plen > 0U) ? payload : NULL, plen);
        r->busy = false;

        if (r->rx_size > total) {
            memmove(r->rx_buf, r->rx_buf + total, r->rx_size - total);
            r->rx_size -= total;
        } else {
            r->rx_size = 0U;
            rx_maybe_shrink(r);
        }
    }
}

/* ============================================================================
 * ARM FatFs storage backend (maps "" / "assets/..." -> "1:/...", "sd/..." -> "0:/...")
 * ============================================================================ */

#ifndef EPASS_HOST_TEST

__attribute__((weak)) void epass_storage_will_modify_path(const char *fatfs_path)
{
    (void)fatfs_path;
}

static bool fatfs_map_path(const char *norm_rel, char *out, size_t out_cap, bool *is_sd)
{
    if (norm_rel && (strcmp(norm_rel, "sd") == 0 || strncmp(norm_rel, "sd/", 3) == 0)) {
        if (is_sd) *is_sd = true;
        if (!vfs_storage_is_sd_mounted()) return false;
        const char *sub = (norm_rel[2] == '/') ? (norm_rel + 3) : "";
        if (sub[0] == '\0') snprintf(out, out_cap, "0:/");
        else                snprintf(out, out_cap, "0:/%s", sub);
        return true;
    }

    if (is_sd) *is_sd = false;
    if (!vfs_storage_is_nand_mounted()) return false;
    if (!norm_rel || norm_rel[0] == '\0') snprintf(out, out_cap, "1:/");
    else                                  snprintf(out, out_cap, "1:/%s", norm_rel);
    return true;
}

static void fatfs_get_info(void *sctx, epm_storage_info_t *out)
{
    (void)sctx;
    vfs_status_t st;
    vfs_storage_get_status(&st);
    out->sd_mounted       = st.sd_mounted;
    out->nand_total_bytes = (uint64_t)st.nand_total_kib * 1024ULL;
    out->nand_free_bytes  = (uint64_t)st.nand_free_kib  * 1024ULL;
    out->sd_total_bytes   = (uint64_t)st.sd_total_kib   * 1024ULL;
    out->sd_free_bytes    = (uint64_t)st.sd_free_kib    * 1024ULL;
}

static int fatfs_list_dir(void *sctx, const char *norm_rel, epm_list_entry_cb_t cb, void *uctx)
{
    (void)sctx;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (!fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) return -1;

    DIR dir;
    if (f_opendir(&dir, fpath) != FR_OK) return -1;

    FILINFO *fno = (FILINFO *)malloc(sizeof(FILINFO));
    if (!fno) {
        f_closedir(&dir);
        return -1;
    }
    bool saw_sd_dir = false;
    for (;;) {
        if (f_readdir(&dir, fno) != FR_OK || fno->fname[0] == '\0') break;
        if (strcmp(fno->fname, ".") == 0 || strcmp(fno->fname, "..") == 0) continue;
        bool is_d = (fno->fattrib & AM_DIR) != 0;
        if (is_d && strcmp(fno->fname, "sd") == 0) saw_sd_dir = true;
        cb(uctx, fno->fname, is_d);
    }
    free(fno);
    f_closedir(&dir);

    /* Expose virtual "sd" directory at root when TF card is mounted */
    if ((!norm_rel || norm_rel[0] == '\0') && !saw_sd_dir) {
        if (vfs_storage_is_sd_mounted()) cb(uctx, "sd", true);
    }
    return 0;
}

static int fatfs_stat_path(void *sctx, const char *norm_rel, epm_stat_t *out)
{
    (void)sctx;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (!fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) return -1;

    if (is_storage_root(norm_rel)) {
        out->is_dir = true;
        out->size = 0;
        return 0;
    }
    FILINFO *fno = (FILINFO *)malloc(sizeof(FILINFO));
    if (!fno) return -1;
    FRESULT fr = f_stat(fpath, fno);
    if (fr != FR_OK) {
        free(fno);
        return -1;
    }
    out->is_dir = (fno->fattrib & AM_DIR) != 0;
    out->size = (uint64_t)fno->fsize;
    free(fno);
    return 0;
}

static int fatfs_mkdir_path(void *sctx, const char *norm_rel, bool parents)
{
    (void)sctx;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (!fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) return -1;

    if (!parents) {
        FRESULT fr = f_mkdir(fpath);
        if (fr == FR_OK && !is_sd) (void)vfs_storage_sync_nand();
        return (fr == FR_OK) ? 0 : -1;
    }

    /* Walk path segments starting after "0:/" or "1:/" */
    char work[EPM_MAX_PATH_LEN + 8];
    snprintf(work, sizeof(work), "%s", fpath);
    for (char *p = work + 3; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            FRESULT fr = f_mkdir(work);
            if (fr != FR_OK && fr != FR_EXIST) return -1;
            *p = '/';
        }
    }
    FRESULT fr = f_mkdir(work);
    if (fr == FR_OK) {
        if (!is_sd) (void)vfs_storage_sync_nand();
        return 0;
    }
    if (fr == FR_EXIST) {
        epm_stat_t st;
        if (fatfs_stat_path(NULL, norm_rel, &st) == 0 && st.is_dir) return 0;
    }
    return -1;
}

static FRESULT fatfs_unlink_with_retry(const char *fpath)
{
    FRESULT fr = f_unlink(fpath);
    for (int attempt = 0; attempt < 2 && (fr == FR_LOCKED || fr == FR_DENIED); attempt++) {
        epass_storage_will_modify_path(fpath);
        vTaskDelay(pdMS_TO_TICKS(40));
        fr = f_unlink(fpath);
    }
    if (fr != FR_OK) {
        s_last_delete_fr = fr;
    }
    return fr;
}

static int fatfs_delete_recursive(const char *fpath, int depth)
{
    if (depth > 8) {
        s_last_delete_fr = FR_TOO_MANY_OPEN_FILES;
        return -1;
    }
    FILINFO *fno = (FILINFO *)malloc(sizeof(FILINFO));
    if (!fno) {
        s_last_delete_fr = FR_NOT_ENOUGH_CORE;
        return -1;
    }
    FRESULT sfr = f_stat(fpath, fno);
    if (sfr != FR_OK) {
        s_last_delete_fr = sfr;
        free(fno);
        return -1;
    }
    bool is_dir = (fno->fattrib & AM_DIR) != 0;
    free(fno);

    if (!is_dir) {
        return (fatfs_unlink_with_retry(fpath) == FR_OK) ? 0 : -1;
    }

    DIR dir;
    FRESULT dfr = f_opendir(&dir, fpath);
    if (dfr != FR_OK) {
        s_last_delete_fr = dfr;
        return -1;
    }
    FILINFO *ent = (FILINFO *)malloc(sizeof(FILINFO));
    char *child = (char *)malloc(EPM_MAX_PATH_LEN + 16);
    if (!ent || !child) {
        s_last_delete_fr = FR_NOT_ENOUGH_CORE;
        free(ent);
        free(child);
        f_closedir(&dir);
        return -1;
    }
    int rc = 0;
    for (;;) {
        if (f_readdir(&dir, ent) != FR_OK || ent->fname[0] == '\0') break;
        if (strcmp(ent->fname, ".") == 0 || strcmp(ent->fname, "..") == 0) continue;
        snprintf(child, EPM_MAX_PATH_LEN + 16, "%s/%s", fpath, ent->fname);
        if (fatfs_delete_recursive(child, depth + 1) != 0) {
            rc = -1;
            break;
        }
    }
    free(ent);
    free(child);
    f_closedir(&dir);
    if (rc != 0) return -1;
    return (fatfs_unlink_with_retry(fpath) == FR_OK) ? 0 : -1;
}

static int fatfs_delete_path(void *sctx, const char *norm_rel)
{
    (void)sctx;
    s_last_delete_fr = FR_OK;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (!fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) {
        s_last_delete_fr = FR_NOT_READY;
        return -1;
    }
    epass_storage_will_modify_path(fpath);
    int rc = fatfs_delete_recursive(fpath, 0);
    if (rc == 0) {
        if (!is_sd) (void)vfs_storage_sync_nand();
        vfs_storage_invalidate_free_cache();
    }
    return rc;
}

static int fatfs_rename_path(void *sctx, const char *from_rel, const char *to_rel)
{
    (void)sctx;
    char src[EPM_MAX_PATH_LEN + 8], dst[EPM_MAX_PATH_LEN + 8];
    bool s1 = false, s2 = false;
    if (!fatfs_map_path(from_rel, src, sizeof(src), &s1) ||
        !fatfs_map_path(to_rel,   dst, sizeof(dst), &s2) || s1 != s2) {
        return -1;
    }
    size_t slen = strlen(src);
    bool is_part = (slen > 5U && strcmp(src + slen - 5U, ".part") == 0);
    if (!is_part) {
        epass_storage_will_modify_path(src);
    }
    /* FatFs f_rename fails if dst exists; unlink existing file first to match POSIX rename() */
    FILINFO *fno = (FILINFO *)malloc(sizeof(FILINFO));
    if (fno) {
        if (f_stat(dst, fno) == FR_OK && (fno->fattrib & AM_DIR) == 0) {
            epass_storage_will_modify_path(dst);
            (void)fatfs_unlink_with_retry(dst);
        }
        free(fno);
    }
    int rc = (f_rename(src, dst) == FR_OK) ? 0 : -1;
    if (rc == 0) {
        if (!s1) (void)vfs_storage_sync_nand();
        vfs_storage_invalidate_free_cache();
    }
    return rc;
}

static void *fatfs_open_read(void *sctx, const char *norm_rel, uint64_t *out_size)
{
    (void)sctx;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (!fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) return NULL;
    FIL *fp = (FIL *)malloc(sizeof(FIL));
    if (!fp) return NULL;
    if (f_open(fp, fpath, FA_READ) != FR_OK) {
        free(fp);
        return NULL;
    }
    if (out_size) *out_size = (uint64_t)f_size(fp);
    return fp;
}

static int fatfs_read_at(void *sctx, void *fh, uint64_t offset, uint8_t *buf, uint32_t len)
{
    (void)sctx;
    FIL *fp = (FIL *)fh;
    if (!fp) return -1;
    if ((uint64_t)f_tell(fp) != offset) {
        if (f_lseek(fp, (FSIZE_t)offset) != FR_OK) return -1;
    }
    UINT br = 0;
    if (f_read(fp, buf, len, &br) != FR_OK) return -1;
    return (int)br;
}

static void fatfs_close_read(void *sctx, void *fh)
{
    (void)sctx;
    FIL *fp = (FIL *)fh;
    if (!fp) return;
    (void)f_close(fp);
    free(fp);
}

static void *fatfs_open_write(void *sctx, const char *norm_rel)
{
    (void)sctx;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (!fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) return NULL;
    FIL *fp = (FIL *)malloc(sizeof(FIL));
    if (!fp) return NULL;
    if (f_open(fp, fpath, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        free(fp);
        return NULL;
    }
    return fp;
}

static int fatfs_write_chunk(void *sctx, void *fh, const uint8_t *buf, uint32_t len)
{
    (void)sctx;
    FIL *fp = (FIL *)fh;
    if (!fp) return -1;
    UINT bw = 0;
    if (f_write(fp, buf, len, &bw) != FR_OK || bw != len) return -1;
    return 0;
}

static int fatfs_close_write(void *sctx, void *fh)
{
    (void)sctx;
    FIL *fp = (FIL *)fh;
    if (!fp) return -1;
    FRESULT fr1 = f_sync(fp);
    FRESULT fr2 = f_close(fp);
    free(fp);
    (void)vfs_storage_sync_nand();
    vfs_storage_invalidate_free_cache();
    return (fr1 == FR_OK && fr2 == FR_OK) ? 0 : -1;
}

static void fatfs_unlink_file(void *sctx, const char *norm_rel)
{
    (void)sctx;
    char fpath[EPM_MAX_PATH_LEN + 8];
    bool is_sd = false;
    if (fatfs_map_path(norm_rel, fpath, sizeof(fpath), &is_sd)) {
        epass_storage_will_modify_path(fpath);
        (void)f_unlink(fpath);
        if (!is_sd) (void)vfs_storage_sync_nand();
        vfs_storage_invalidate_free_cache();
    }
}

void epm_fatfs_storage_init(epm_storage_ops_t *out_ops)
{
    if (!out_ops) return;
    memset(out_ops, 0, sizeof(*out_ops));
    out_ops->get_info    = fatfs_get_info;
    out_ops->list_dir    = fatfs_list_dir;
    out_ops->stat_path   = fatfs_stat_path;
    out_ops->mkdir_path  = fatfs_mkdir_path;
    out_ops->delete_path = fatfs_delete_path;
    out_ops->rename_path = fatfs_rename_path;
    out_ops->open_read   = fatfs_open_read;
    out_ops->read_at     = fatfs_read_at;
    out_ops->close_read  = fatfs_close_read;
    out_ops->open_write  = fatfs_open_write;
    out_ops->write_chunk = fatfs_write_chunk;
    out_ops->close_write = fatfs_close_write;
    out_ops->unlink_file = fatfs_unlink_file;
}

#endif /* !EPASS_HOST_TEST */
