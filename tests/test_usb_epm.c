#include "usb_epm_responder.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================================
 * Minimal in-memory mock storage backend
 * ============================================================================ */

typedef struct {
    bool     used;
    bool     is_dir;
    char     path[128];
    uint8_t *data;
    size_t   len;
    size_t   cap;
} mock_node_t;

typedef struct {
    mock_node_t nodes[32];
} mock_fs_t;

static mock_node_t *mock_find(mock_fs_t *fs, const char *path)
{
    for (size_t i = 0; i < 32; i++) {
        if (fs->nodes[i].used && strcmp(fs->nodes[i].path, path) == 0) {
            return &fs->nodes[i];
        }
    }
    return NULL;
}

static mock_node_t *mock_alloc(mock_fs_t *fs, const char *path, bool is_dir)
{
    mock_node_t *n = mock_find(fs, path);
    if (n) {
        free(n->data);
        n->data = NULL;
        n->len = n->cap = 0;
        n->is_dir = is_dir;
        return n;
    }
    for (size_t i = 0; i < 32; i++) {
        if (!fs->nodes[i].used) {
            memset(&fs->nodes[i], 0, sizeof(fs->nodes[i]));
            fs->nodes[i].used = true;
            fs->nodes[i].is_dir = is_dir;
            snprintf(fs->nodes[i].path, sizeof(fs->nodes[i].path), "%s", path);
            return &fs->nodes[i];
        }
    }
    return NULL;
}

static void mock_get_info(void *sctx, epm_storage_info_t *out)
{
    (void)sctx;
    out->sd_mounted       = false;
    out->nand_total_bytes = 96ULL * 1024ULL * 1024ULL;
    out->nand_free_bytes  = 64ULL * 1024ULL * 1024ULL;
    out->sd_total_bytes   = 0;
    out->sd_free_bytes    = 0;
}

static int mock_list_dir(void *sctx, const char *norm_rel, epm_list_entry_cb_t cb, void *uctx)
{
    mock_fs_t *fs = (mock_fs_t *)sctx;
    size_t plen = strlen(norm_rel);
    for (size_t i = 0; i < 32; i++) {
        if (!fs->nodes[i].used) continue;
        const char *p = fs->nodes[i].path;
        if (plen == 0U) {
            if (!strchr(p, '/')) cb(uctx, p, fs->nodes[i].is_dir);
        } else {
            if (strncmp(p, norm_rel, plen) == 0 && p[plen] == '/') {
                const char *sub = p + plen + 1U;
                if (!strchr(sub, '/')) cb(uctx, sub, fs->nodes[i].is_dir);
            }
        }
    }
    return 0;
}

static int mock_stat_path(void *sctx, const char *norm_rel, epm_stat_t *out)
{
    mock_fs_t *fs = (mock_fs_t *)sctx;
    if (norm_rel[0] == '\0') {
        out->is_dir = true;
        out->size = 0;
        return 0;
    }
    mock_node_t *n = mock_find(fs, norm_rel);
    if (!n) return -1;
    out->is_dir = n->is_dir;
    out->size = n->len;
    return 0;
}

static int mock_mkdir_path(void *sctx, const char *norm_rel, bool parents)
{
    (void)parents;
    mock_fs_t *fs = (mock_fs_t *)sctx;
    return mock_alloc(fs, norm_rel, true) ? 0 : -1;
}

static int mock_delete_path(void *sctx, const char *norm_rel)
{
    mock_fs_t *fs = (mock_fs_t *)sctx;
    mock_node_t *n = mock_find(fs, norm_rel);
    if (!n) return -1;
    free(n->data);
    memset(n, 0, sizeof(*n));
    return 0;
}

static int mock_rename_path(void *sctx, const char *from_rel, const char *to_rel)
{
    mock_fs_t *fs = (mock_fs_t *)sctx;
    mock_node_t *src = mock_find(fs, from_rel);
    if (!src) return -1;
    mock_node_t *dst = mock_find(fs, to_rel);
    if (dst && dst != src) {
        free(dst->data);
        memset(dst, 0, sizeof(*dst));
    }
    snprintf(src->path, sizeof(src->path), "%s", to_rel);
    return 0;
}

static void *mock_open_read(void *sctx, const char *norm_rel, uint64_t *out_size)
{
    mock_fs_t *fs = (mock_fs_t *)sctx;
    mock_node_t *n = mock_find(fs, norm_rel);
    if (!n || n->is_dir) return NULL;
    if (out_size) *out_size = n->len;
    return n;
}

static int mock_read_at(void *sctx, void *fh, uint64_t offset, uint8_t *buf, uint32_t len)
{
    (void)sctx;
    mock_node_t *n = (mock_node_t *)fh;
    if (offset >= n->len) return 0;
    size_t avail = n->len - (size_t)offset;
    size_t got = (len < avail) ? len : avail;
    memcpy(buf, n->data + offset, got);
    return (int)got;
}

static void mock_close_read(void *sctx, void *fh) { (void)sctx; (void)fh; }

static void *mock_open_write(void *sctx, const char *norm_rel)
{
    mock_fs_t *fs = (mock_fs_t *)sctx;
    return mock_alloc(fs, norm_rel, false);
}

static int mock_write_chunk(void *sctx, void *fh, const uint8_t *buf, uint32_t len)
{
    (void)sctx;
    mock_node_t *n = (mock_node_t *)fh;
    if (n->len + len > n->cap) {
        size_t nc = n->cap ? n->cap * 2U : 256U;
        while (nc < n->len + len) nc *= 2U;
        uint8_t *nb = (uint8_t *)realloc(n->data, nc);
        if (!nb) return -1;
        n->data = nb;
        n->cap = nc;
    }
    memcpy(n->data + n->len, buf, len);
    n->len += len;
    return 0;
}

static int mock_close_write(void *sctx, void *fh) { (void)sctx; (void)fh; return 0; }

static void mock_unlink(void *sctx, const char *norm_rel) { (void)mock_delete_path(sctx, norm_rel); }

/* ============================================================================
 * TX capture & wire helpers
 * ============================================================================ */

typedef struct {
    uint8_t buf[200000];
    size_t  len;
    int     dirty_count;
} tx_cap_t;

static int cap_tx(void *ctx, const uint8_t *data, uint32_t len)
{
    tx_cap_t *c = (tx_cap_t *)ctx;
    assert(c->len + len <= sizeof(c->buf));
    memcpy(c->buf + c->len, data, len);
    c->len += len;
    return 0;
}

static void on_dirty(void *ctx)
{
    ((tx_cap_t *)ctx)->dirty_count++;
}

static int mock_exec(void *ctx, const char *cmd, char *out_buf, size_t out_cap, size_t *out_len)
{
    (void)ctx;
    *out_len = (size_t)snprintf(out_buf, out_cap, "EXEC:%s\n", cmd);
    return 0;
}

typedef struct {
    uint32_t last_max_w;
    uint32_t last_max_h;
    int      call_count;
} mock_screen_ctx_t;

static int mock_screen_capture(void *ctx, uint8_t *out_buf, size_t out_cap,
                               uint32_t max_w, uint32_t max_h,
                               uint32_t *out_w, uint32_t *out_h)
{
    mock_screen_ctx_t *mc = (mock_screen_ctx_t *)ctx;
    mc->last_max_w = max_w;
    mc->last_max_h = max_h;
    mc->call_count++;
    uint32_t w = (max_w < 32U) ? max_w : 32U;
    uint32_t h = (max_h < 48U) ? max_h : 48U;
    size_t need = (size_t)w * (size_t)h * 2U;
    if (need > out_cap) return -1;
    for (uint32_t i = 0; i < w * h; i++) {
        uint16_t px = (uint16_t)(0xF800U ^ (i & 0x1FU)); /* deterministic RGB565 LE pattern */
        out_buf[i * 2U + 0U] = (uint8_t)(px & 0xFFU);
        out_buf[i * 2U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
    }
    *out_w = w;
    *out_h = h;
    return 0;
}

static uint64_t g_now_ms = 1000ULL;
static uint64_t mock_now_ms(void *ctx) { (void)ctx; return g_now_ms; }

static void wr_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t rd_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static size_t build_kv(uint8_t *out, int n, const char **keys, const char **vals)
{
    wr_le16(out, (uint16_t)n);
    size_t off = 2;
    for (int i = 0; i < n; i++) {
        uint16_t kl = (uint16_t)strlen(keys[i]);
        uint16_t vl = (uint16_t)strlen(vals[i]);
        wr_le16(out + off, kl);
        wr_le16(out + off + 2, vl);
        off += 4;
        memcpy(out + off, keys[i], kl); off += kl;
        memcpy(out + off, vals[i], vl); off += vl;
    }
    return off;
}

static void feed_frame_chunked(epm_responder_t *r, uint16_t type, uint32_t req_id,
                               const uint8_t *payload, uint32_t plen, uint32_t step)
{
    uint8_t frame[4096];
    assert(EPM_HEADER_SIZE + plen <= sizeof(frame));
    wr_le32(frame + 0,  EPM_MAGIC);
    wr_le16(frame + 4,  EPM_VERSION);
    wr_le16(frame + 6,  type);
    wr_le32(frame + 8,  0);
    wr_le32(frame + 12, req_id);
    wr_le32(frame + 16, plen);
    wr_le32(frame + 20, plen ? epm_crc32(payload, plen) : 0U);
    if (plen) memcpy(frame + EPM_HEADER_SIZE, payload, plen);

    size_t total = EPM_HEADER_SIZE + plen;
    for (size_t off = 0; off < total; off += step) {
        uint32_t n = (total - off > step) ? step : (uint32_t)(total - off);
        epm_responder_on_rx(r, frame + off, n);
    }
}

static void expect_frame(tx_cap_t *c, uint16_t exp_type, uint32_t exp_req,
                         const uint8_t **out_payload, uint32_t *out_plen)
{
    assert(c->len >= EPM_HEADER_SIZE);
    assert(rd_le32(c->buf + 0) == EPM_MAGIC);
    assert(rd_le16(c->buf + 4) == EPM_VERSION);
    assert(rd_le16(c->buf + 6) == exp_type);
    assert(rd_le32(c->buf + 12) == exp_req);
    uint32_t plen = rd_le32(c->buf + 16);
    uint32_t crc  = rd_le32(c->buf + 20);
    assert(EPM_HEADER_SIZE + plen == c->len);
    uint32_t actual = plen ? epm_crc32(c->buf + EPM_HEADER_SIZE, plen) : 0U;
    assert(actual == crc);
    if (out_payload) *out_payload = c->buf + EPM_HEADER_SIZE;
    if (out_plen) *out_plen = plen;
}

static bool kv_contains(const uint8_t *pl, uint32_t plen, const char *key, const char *val)
{
    uint16_t cnt = rd_le16(pl);
    size_t off = 2;
    for (uint16_t i = 0; i < cnt; i++) {
        uint16_t kl = rd_le16(pl + off);
        uint16_t vl = rd_le16(pl + off + 2);
        off += 4;
        if (kl == strlen(key) && memcmp(pl + off, key, kl) == 0 &&
            vl == strlen(val) && memcmp(pl + off + kl, val, vl) == 0) {
            return true;
        }
        off += kl + vl;
    }
    return false;
}

int main(void)
{
    mock_fs_t fs;
    memset(&fs, 0, sizeof(fs));
    mock_alloc(&fs, "assets", true);

    epm_storage_ops_t stor = {
        .sctx        = &fs,
        .get_info    = mock_get_info,
        .list_dir    = mock_list_dir,
        .stat_path   = mock_stat_path,
        .mkdir_path  = mock_mkdir_path,
        .delete_path = mock_delete_path,
        .rename_path = mock_rename_path,
        .open_read   = mock_open_read,
        .read_at     = mock_read_at,
        .close_read  = mock_close_read,
        .open_write  = mock_open_write,
        .write_chunk = mock_write_chunk,
        .close_write = mock_close_write,
        .unlink_file = mock_unlink,
    };

    tx_cap_t cap;
    memset(&cap, 0, sizeof(cap));
    epm_responder_t resp;
    epm_responder_init(&resp, &stor, cap_tx, &cap, on_dirty, &cap, mock_exec, NULL, mock_now_ms, NULL);

    /* 1. Garbage prefix + HELLO split into 7-byte chunks -> magic resync + STATUS */
    const uint8_t junk[5] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00 };
    epm_responder_on_rx(&resp, junk, sizeof(junk));
    feed_frame_chunked(&resp, EPM_MSG_HELLO, 1, NULL, 0, 7);
    const uint8_t *pl = NULL; uint32_t plen = 0;
    expect_frame(&cap, EPM_MSG_STATUS, 1, &pl, &plen);
    assert(kv_contains(pl, plen, "service", "usb_responder"));
    assert(kv_contains(pl, plen, "version", "1"));

    /* 2. DEVINFO */
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_DEVINFO, 2, NULL, 0, 64);
    expect_frame(&cap, EPM_MSG_DEVINFO, 2, &pl, &plen);
    assert(kv_contains(pl, plen, "model", "ArkEPass F1C200s v0.6"));
    assert(kv_contains(pl, plen, "platform", "suniv-freertos"));
    assert(kv_contains(pl, plen, "sd_mounted", "0"));

    /* 3. FILE_MKDIR + FILE_PUT_BEGIN / CHUNK (with 4-byte tid) / END */
    uint8_t kvbuf[256];
    const char *mk_k[] = { "path", "parents" };
    const char *mk_v[] = { "assets/ami", "1" };
    size_t kvl = build_kv(kvbuf, 2, mk_k, mk_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_MKDIR, 3, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_STATUS, 3, &pl, &plen);
    assert(kv_contains(pl, plen, "status", "ok"));
    assert(cap.dirty_count == 0);

    const char *pb_k[] = { "path", "desire_storage", "perm" };
    const char *pb_v[] = { "assets/ami/hello.txt", "nand", "0644" };
    kvl = build_kv(kvbuf, 3, pb_k, pb_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_PUT_BEGIN, 100, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_STATUS, 100, &pl, &plen);
    assert(kv_contains(pl, plen, "transfer_id", "request_id"));
    assert(epm_responder_has_active_upload(&resp));

    uint8_t chunk1[12];
    wr_le32(chunk1, 100U);
    memcpy(chunk1 + 4, "Rhodes!!", 8);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_PUT_CHUNK, 101, chunk1, sizeof(chunk1), 5);
    expect_frame(&cap, EPM_MSG_STATUS, 101, &pl, &plen);

    uint8_t endp[4];
    wr_le32(endp, 100U);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_PUT_END, 102, endp, sizeof(endp), 64);
    expect_frame(&cap, EPM_MSG_STATUS, 102, &pl, &plen);
    assert(!epm_responder_has_active_upload(&resp));
    assert(cap.dirty_count == 1);

    /* 4. FILE_STAT + FILE_GET full & ranged */
    const char *st_k[] = { "path" };
    const char *st_v[] = { "assets/ami/hello.txt" };
    kvl = build_kv(kvbuf, 1, st_k, st_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_STAT, 103, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_STATUS, 103, &pl, &plen);
    assert(kv_contains(pl, plen, "size", "8"));
    assert(kv_contains(pl, plen, "type", "file"));

    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_GET, 104, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_FILE_GET, 104, &pl, &plen);
    assert(plen == 8U && memcmp(pl, "Rhodes!!", 8) == 0);

    const char *rg_k[] = { "path", "offset", "length" };
    const char *rg_v[] = { "assets/ami/hello.txt", "2", "4" };
    kvl = build_kv(kvbuf, 3, rg_k, rg_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_GET, 105, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_FILE_GET, 105, &pl, &plen);
    assert(plen == 4U && memcmp(pl, "odes", 4) == 0);

    /* 5. FILE_LIST */
    const char *ls_k[] = { "path" };
    const char *ls_v[] = { "assets/ami" };
    kvl = build_kv(kvbuf, 1, ls_k, ls_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_LIST, 106, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_STATUS, 106, &pl, &plen);
    assert(kv_contains(pl, plen, "files", "hello.txt"));

    /* 6. FILE_RENAME + FILE_DELETE */
    const char *rn_k[] = { "from", "to" };
    const char *rn_v[] = { "assets/ami/hello.txt", "assets/ami/world.txt" };
    kvl = build_kv(kvbuf, 2, rn_k, rn_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_RENAME, 107, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_STATUS, 107, &pl, &plen);

    const char *dl_k[] = { "path" };
    const char *dl_v[] = { "assets/ami/world.txt" };
    kvl = build_kv(kvbuf, 1, dl_k, dl_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_DELETE, 108, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_STATUS, 108, &pl, &plen);
    assert(cap.dirty_count >= 3);

    /* 7. COMMAND_EXEC */
    uint8_t cmdp[32];
    wr_le32(cmdp + 0, 5000);
    wr_le32(cmdp + 4, 4096);
    wr_le32(cmdp + 8, 4096);
    wr_le32(cmdp + 12, 4);
    memcpy(cmdp + 16, "info", 4);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_COMMAND_EXEC, 109, cmdp, 20, 64);
    expect_frame(&cap, EPM_MSG_COMMAND_RESULT, 109, &pl, &plen);
    assert(rd_le32(pl + 0) == 0U);
    uint32_t sout = rd_le32(pl + 12);
    assert(sout == 10U && memcmp(pl + 20, "EXEC:info\n", 10) == 0);

    /* 8. Path traversal rejected */
    const char *bad_k[] = { "path" };
    const char *bad_v[] = { "../etc/passwd" };
    kvl = build_kv(kvbuf, 1, bad_k, bad_v);
    cap.len = 0;
    feed_frame_chunked(&resp, EPM_MSG_FILE_STAT, 110, kvbuf, (uint32_t)kvl, 64);
    expect_frame(&cap, EPM_MSG_ERROR, 110, &pl, &plen);

    /* 9. Large 64 KiB FILE_PUT_CHUNK: dynamic next_rx_size batching + zero-copy + rx_buf shrink */
    {
        const char *lb_k[] = { "path", "perm" };
        const char *lb_v[] = { "assets/ami/large64k.bin", "0644" };
        kvl = build_kv(kvbuf, 2, lb_k, lb_v);
        cap.len = 0;
        feed_frame_chunked(&resp, EPM_MSG_FILE_PUT_BEGIN, 200, kvbuf, (uint32_t)kvl, 64);
        expect_frame(&cap, EPM_MSG_STATUS, 200, &pl, &plen);

        const uint32_t data_len = 65536U;
        const uint32_t pay_len = 4U + data_len;
        const uint32_t frame_len = EPM_HEADER_SIZE + pay_len;
        uint8_t *big_frame = (uint8_t *)malloc(frame_len);
        assert(big_frame != NULL);
        wr_le32(big_frame + EPM_HEADER_SIZE, 200U);
        for (uint32_t i = 0; i < data_len; i++) {
            big_frame[EPM_HEADER_SIZE + 4U + i] = (uint8_t)((i * 131U + 17U) & 0xFFU);
        }
        wr_le32(big_frame + 0,  EPM_MAGIC);
        wr_le16(big_frame + 4,  EPM_VERSION);
        wr_le16(big_frame + 6,  EPM_MSG_FILE_PUT_CHUNK);
        wr_le32(big_frame + 8,  0);
        wr_le32(big_frame + 12, 201);
        wr_le32(big_frame + 16, pay_len);
        wr_le32(big_frame + 20, epm_crc32(big_frame + EPM_HEADER_SIZE, pay_len));

        cap.len = 0;
        uint32_t off = 0;
        uint32_t batch_4k = 0;
        assert(epm_responder_next_rx_size(&resp, 4096U, 64U) == 64U);
        while (off < frame_len) {
            uint32_t want = epm_responder_next_rx_size(&resp, 4096U, 64U);
            assert(want > 0U && want <= 4096U);
            if (want == 4096U) batch_4k++;
            uint32_t take = (frame_len - off < want) ? (frame_len - off) : want;
            epm_responder_on_rx(&resp, big_frame + off, take);
            off += take;
        }
        assert(batch_4k >= 15U);
        expect_frame(&cap, EPM_MSG_STATUS, 201, &pl, &plen);
        /* rx_buf must shrink back to base capacity after large frame completes */
        assert(resp.rx_size == 0U);
        assert(resp.rx_cap <= 4096U);

        wr_le32(endp, 200U);
        cap.len = 0;
        feed_frame_chunked(&resp, EPM_MSG_FILE_PUT_END, 202, endp, sizeof(endp), 64);
        expect_frame(&cap, EPM_MSG_STATUS, 202, &pl, &plen);

        const char *lg_k[] = { "path" };
        const char *lg_v[] = { "assets/ami/large64k.bin" };
        kvl = build_kv(kvbuf, 1, lg_k, lg_v);
        cap.len = 0;
        feed_frame_chunked(&resp, EPM_MSG_FILE_GET, 203, kvbuf, (uint32_t)kvl, 64);
        expect_frame(&cap, EPM_MSG_FILE_GET, 203, &pl, &plen);
        assert(plen == data_len);
        assert(memcmp(pl, big_frame + EPM_HEADER_SIZE + 4U, data_len) == 0);
        free(big_frame);
    }

    /* 10. EPM_MSG_SCREEN_FRAME (31): binary header, RGB565 LE payload, clamp & zero storage mutation */
    {
        mock_screen_ctx_t msc;
        memset(&msc, 0, sizeof(msc));
        epm_responder_set_screen_frame_cb(&resp, mock_screen_capture, &msc);

        int dirty_before = cap.dirty_count;
        uint64_t mut_before = resp.last_mut_ms;
        g_now_ms += 10000ULL;

        /* 10a. Empty payload -> default max_w=180, max_h=320 */
        cap.len = 0;
        feed_frame_chunked(&resp, EPM_MSG_SCREEN_FRAME, 300, NULL, 0, 64);
        expect_frame(&cap, EPM_MSG_SCREEN_FRAME, 300, &pl, &plen);
        assert(msc.call_count == 1 && msc.last_max_w == 180U && msc.last_max_h == 320U);
        assert(rd_le16(pl + 0) == 32U);
        assert(rd_le16(pl + 2) == 48U);
        assert(rd_le16(pl + 4) == 1U); /* RGB565_LE */
        assert(rd_le16(pl + 6) == 0U); /* flags */
        assert(rd_le32(pl + 8) == 1U); /* seq = 1 */
        assert(plen == 12U + 32U * 48U * 2U);
        assert(pl[12] == 0x00U && pl[13] == 0xF8U); /* pixel 0 = 0xF800 LE */
        /* Must NOT trigger dirty_cb or storage mutation timestamp */
        assert(cap.dirty_count == dirty_before);
        assert(resp.last_mut_ms == mut_before);

        /* 10b. KV payload with oversized dims -> clamped to 240x360, seq increments to 2 */
        const char *sf_k[] = { "max_w", "max_h" };
        const char *sf_v[] = { "999", "999" };
        kvl = build_kv(kvbuf, 2, sf_k, sf_v);
        cap.len = 0;
        feed_frame_chunked(&resp, EPM_MSG_SCREEN_FRAME, 301, kvbuf, (uint32_t)kvl, 64);
        expect_frame(&cap, EPM_MSG_SCREEN_FRAME, 301, &pl, &plen);
        assert(msc.call_count == 2 && msc.last_max_w == 240U && msc.last_max_h == 360U);
        assert(rd_le32(pl + 8) == 2U); /* seq = 2 */
        assert(cap.dirty_count == dirty_before);
        assert(resp.last_mut_ms == mut_before);
    }

    epm_responder_deinit(&resp);
    for (size_t i = 0; i < 32; i++) free(fs.nodes[i].data);
    printf("test_usb_epm: ALL PASSED\n");
    return 0;
}
