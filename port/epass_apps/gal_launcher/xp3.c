/*
 * ArkEPass GalLauncher - XP3 archive reader
 *
 * Supported format (see reference: unigal xp3.py / KiriKiri XP3 docs):
 *   header : "XP3\r\n \n\x1a\x8b\x67\x01" + u64 index_offset
 *   v2 wrap: at index_offset: u8 0x80 + u64 table_size + u64 real_index_offset
 *   index  : u8 flag (0 raw / 1 zlib), u64 stored_len,
 *            [u64 original_len + zlib data when flag==1]
 *   chunks : 4-byte tag + u64 length + body
 *   "File" : nested "info" / "segm" / "adlr" / "time" chunks
 */
#include "xp3.h"

#include <stdlib.h>
#include <string.h>

#include "vendor/miniz/miniz.h"

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int seek_abs(FILE *fp, uint64_t off)
{
#if defined(_WIN32)
    return _fseeki64(fp, (__int64)off, SEEK_SET) == 0 ? 0 : -1;
#else
    /* Newlib on ARM926 has a 32-bit long: archives above 2 GiB are not
       addressable with plain fseek. Keep the limit explicit. */
    if (off > 0x7FFFFFFFULL) {
        return -1;
    }
    return fseek(fp, (long)off, SEEK_SET) == 0 ? 0 : -1;
#endif
}

static int64_t tell_abs(FILE *fp)
{
#if defined(_WIN32)
    return (int64_t)_ftelli64(fp);
#else
    return (int64_t)ftell(fp);
#endif
}

static int read_exact(FILE *fp, void *dst, size_t len)
{
    if (len == 0U) {
        return 0;
    }
    return fread(dst, 1U, len, fp) == len ? 0 : -1;
}

static void set_err(char *err, size_t cap, const char *msg)
{
    if (err && cap) {
        snprintf(err, cap, "%s", msg ? msg : "");
    }
}

static bool ascii_ieq(const char *a, const char *b, bool slash_norm)
{
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (slash_norm) {
            if (ca == '\\') ca = '/';
            if (cb == '\\') cb = '/';
        }
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

static const char *skip_dot_slash(const char *s)
{
    while (s[0] == '.' && s[1] == '/') {
        s += 2;
    }
    return s;
}

/* UTF-16LE -> UTF-8 (handles surrogate pairs, replaces malformed units). */
static char *utf16le_to_utf8(const uint8_t *src, size_t units)
{
    if (units > (SIZE_MAX - 1U) / 3U) {
        return NULL;
    }
    size_t cap = units * 3U + 1U;
    char *out = (char *)malloc(cap);
    if (!out) {
        return NULL;
    }
    size_t o = 0;
    for (size_t i = 0; i < units; i++) {
        uint16_t c = rd16(src + i * 2U);
        uint32_t cp = c;
        if (c >= 0xD800U && c <= 0xDBFFU) {
            if (i + 1U < units) {
                uint16_t c2 = rd16(src + (i + 1U) * 2U);
                if (c2 >= 0xDC00U && c2 <= 0xDFFFU) {
                    cp = 0x10000UL + (((uint32_t)c - 0xD800UL) << 10) +
                         ((uint32_t)c2 - 0xDC00UL);
                    i++;
                } else {
                    cp = 0xFFFDU;
                }
            } else {
                cp = 0xFFFDU;
            }
        } else if (c >= 0xDC00U && c <= 0xDFFFU) {
            cp = 0xFFFDU;
        }

        if (cp < 0x80U) {
            out[o++] = (char)cp;
        } else if (cp < 0x800U) {
            out[o++] = (char)(0xC0U | (cp >> 6));
            out[o++] = (char)(0x80U | (cp & 0x3FU));
        } else if (cp < 0x10000U) {
            out[o++] = (char)(0xE0U | (cp >> 12));
            out[o++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
            out[o++] = (char)(0x80U | (cp & 0x3FU));
        } else {
            out[o++] = (char)(0xF0U | (cp >> 18));
            out[o++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
            out[o++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
            out[o++] = (char)(0x80U | (cp & 0x3FU));
        }
    }
    out[o] = '\0';
    return out;
}

static void normalize_name(char *s)
{
    size_t n = strlen(s);
    while (n > 0U && s[n - 1U] == '\0') {
        s[--n] = '\0';
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\') {
            s[i] = '/';
        }
    }
}

static void free_entry_contents(xp3_entry_t *e)
{
    free(e->name);
    free(e->segments);
    e->name = NULL;
    e->segments = NULL;
    e->segment_count = 0U;
}

static bool append_segment(xp3_entry_t *e, const xp3_segment_t *seg)
{
    if (e->segment_count >= 65536U) {
        return false;
    }
    xp3_segment_t *grown = (xp3_segment_t *)realloc(
        e->segments, (e->segment_count + 1U) * sizeof(*grown));
    if (!grown) {
        return false;
    }
    e->segments = grown;
    e->segments[e->segment_count++] = *seg;
    return true;
}

static int parse_file_chunk(xp3_archive_t *arc, const uint8_t *body, size_t len,
                            char *err, size_t err_cap)
{
    xp3_entry_t e;
    memset(&e, 0, sizeof(e));
    bool have_info = false;
    size_t pos = 0U;

    while (pos + 12U <= len) {
        const uint8_t *tag = body + pos;
        uint64_t csize = rd64(body + pos + 4U);
        if (csize > (uint64_t)(len - pos - 12U)) {
            set_err(err, err_cap, "XP3 File sub-chunk out of bounds");
            free_entry_contents(&e);
            return XP3_ERR_CORRUPT;
        }
        const uint8_t *d = body + pos + 12U;
        size_t dl = (size_t)csize;

        if (memcmp(tag, "info", 4U) == 0) {
            if (dl < 22U) {
                set_err(err, err_cap, "XP3 info chunk too small");
                free_entry_contents(&e);
                return XP3_ERR_CORRUPT;
            }
            e.info_flags = rd32(d);
            uint16_t name_len = rd16(d + 20U);
            size_t room = dl - 22U;
            size_t use_bytes;
            /* krkrz stores character count; some writers store byte count. */
            if ((size_t)name_len * 2U <= room) {
                use_bytes = (size_t)name_len * 2U;
            } else if ((size_t)name_len <= room) {
                use_bytes = (size_t)name_len;
            } else {
                use_bytes = room;
            }
            char *name = utf16le_to_utf8(d + 22U, use_bytes / 2U);
            if (!name) {
                free_entry_contents(&e);
                return XP3_ERR_NOMEM;
            }
            normalize_name(name);
            free(e.name);
            e.name = name;
            have_info = true;
        } else if (memcmp(tag, "segm", 4U) == 0) {
            for (size_t sp = 0U; sp + 28U <= dl; sp += 28U) {
                xp3_segment_t seg;
                memset(&seg, 0, sizeof(seg));
                seg.flags = rd32(d + sp);
                seg.offset = rd64(d + sp + 4U);
                seg.orig_size = rd64(d + sp + 12U);
                seg.comp_size = rd64(d + sp + 20U);
                seg.compressed = (seg.flags & 0x7U) == 1U;
                if (!append_segment(&e, &seg)) {
                    free_entry_contents(&e);
                    return XP3_ERR_NOMEM;
                }
            }
        } else if (memcmp(tag, "adlr", 4U) == 0 && dl >= 4U) {
            e.adler32 = rd32(d);
        }
        /* "time" and unknown chunks are ignored. */
        pos += 12U + dl;
    }

    if (!have_info && (!e.name || e.name[0] == '\0')) {
        /* Placeholder entries without a usable name carry no resources. */
        free_entry_contents(&e);
        return XP3_OK;
    }

    for (size_t i = 0U; i < e.segment_count; i++) {
        if (e.orig_size > UINT64_MAX - e.segments[i].orig_size ||
            e.comp_size > UINT64_MAX - e.segments[i].comp_size) {
            free_entry_contents(&e);
            return XP3_ERR_CORRUPT;
        }
        e.orig_size += e.segments[i].orig_size;
        e.comp_size += e.segments[i].comp_size;
    }

    xp3_entry_t *grown = (xp3_entry_t *)realloc(
        arc->entries, (arc->entry_count + 1U) * sizeof(*grown));
    if (!grown) {
        free_entry_contents(&e);
        return XP3_ERR_NOMEM;
    }
    arc->entries = grown;
    arc->entries[arc->entry_count++] = e;
    return XP3_OK;
}

static int parse_index(xp3_archive_t *arc, const uint8_t *idx, size_t idx_len,
                       char *err, size_t err_cap)
{
    size_t pos = 0U;
    while (pos + 12U <= idx_len) {
        const uint8_t *tag = idx + pos;
        uint64_t csize = rd64(idx + pos + 4U);
        if (csize > (uint64_t)(idx_len - pos - 12U)) {
            set_err(err, err_cap, "XP3 index chunk out of bounds");
            return XP3_ERR_CORRUPT;
        }
        const uint8_t *body = idx + pos + 12U;
        size_t blen = (size_t)csize;
        int rc = XP3_OK;
        if (memcmp(tag, "File", 4U) == 0) {
            rc = parse_file_chunk(arc, body, blen, err, err_cap);
        }
        /* "eliF" (encrypted name table), "Hxv4" and other custom top-level
           chunks are intentionally unsupported. */
        if (rc != XP3_OK) {
            return rc;
        }
        pos += 12U + blen;
    }
    return XP3_OK;
}

int xp3_open(xp3_archive_t *arc, const char *path, char *err, size_t err_cap)
{
    static const uint8_t magic[XP3_MAGIC_LEN] = {
        'X', 'P', '3', '\r', '\n', ' ', '\n', 0x1A, 0x8B, 0x67, 0x01
    };
    if (!arc || !path) {
        set_err(err, err_cap, "XP3: invalid argument");
        return XP3_ERR_ARG;
    }
    memset(arc, 0, sizeof(*arc));
    snprintf(arc->path, sizeof(arc->path), "%s", path);

    arc->fp = fopen(path, "rb");
    if (!arc->fp) {
        set_err(err, err_cap, "XP3: cannot open archive");
        return XP3_ERR_IO;
    }
    if (fseek(arc->fp, 0, SEEK_END) != 0) {
        set_err(err, err_cap, "XP3: seek failed");
        goto io_fail;
    }
    int64_t fsz = tell_abs(arc->fp);
    if (fsz < (int64_t)(XP3_MAGIC_LEN + 8U)) {
        set_err(err, err_cap, "XP3: file too small");
        goto bad_magic;
    }
    arc->file_size = (uint64_t)fsz;

    uint8_t hdr[XP3_MAGIC_LEN + 8U];
    if (seek_abs(arc->fp, 0U) != 0 || read_exact(arc->fp, hdr, sizeof(hdr)) != 0) {
        set_err(err, err_cap, "XP3: header read failed");
        goto io_fail;
    }
    if (memcmp(hdr, magic, XP3_MAGIC_LEN) != 0) {
        set_err(err, err_cap, "XP3: bad magic");
        goto bad_magic;
    }

    uint64_t index_off = rd64(hdr + XP3_MAGIC_LEN);
    if (index_off < (uint64_t)(XP3_MAGIC_LEN + 8U) || index_off >= arc->file_size) {
        set_err(err, err_cap, "XP3: invalid index offset");
        goto corrupt;
    }

    if (seek_abs(arc->fp, index_off) != 0) {
        set_err(err, err_cap, "XP3: index seek failed");
        goto io_fail;
    }
    uint8_t flag = 0U;
    if (read_exact(arc->fp, &flag, 1U) != 0) {
        set_err(err, err_cap, "XP3: index header read failed");
        goto io_fail;
    }

    /* KiriKiriZ wraps the index: 0x80, u64 table_size, u64 real_offset. */
    if (flag == 0x80U) {
        uint8_t wrap[16];
        if (read_exact(arc->fp, wrap, sizeof(wrap)) != 0) {
            set_err(err, err_cap, "XP3: v2 index wrapper truncated");
            goto io_fail;
        }
        uint64_t real_off = rd64(wrap + 8U);
        if (real_off < (uint64_t)(XP3_MAGIC_LEN + 8U) || real_off >= arc->file_size) {
            set_err(err, err_cap, "XP3: invalid v2 index offset");
            goto corrupt;
        }
        if (seek_abs(arc->fp, real_off) != 0 ||
            read_exact(arc->fp, &flag, 1U) != 0) {
            set_err(err, err_cap, "XP3: v2 index seek failed");
            goto io_fail;
        }
    }

    if (flag != 0U && flag != 1U) {
        set_err(err, err_cap, "XP3: unsupported/encrypted index flag");
        goto encrypted;
    }
    uint8_t lenbuf[8];
    if (read_exact(arc->fp, lenbuf, sizeof(lenbuf)) != 0) {
        set_err(err, err_cap, "XP3: index length read failed");
        goto io_fail;
    }
    uint64_t stored_len = rd64(lenbuf);
    if (stored_len == 0U || stored_len > XP3_MAX_INDEX_BYTES) {
        set_err(err, err_cap, "XP3: index size out of range");
        goto corrupt;
    }

    uint8_t *idx = NULL;
    size_t idx_len = 0U;
    if (flag == 0U) {
        idx = (uint8_t *)malloc((size_t)stored_len);
        if (!idx) {
            set_err(err, err_cap, "XP3: out of memory for index");
            goto nomem;
        }
        if (read_exact(arc->fp, idx, (size_t)stored_len) != 0) {
            free(idx);
            set_err(err, err_cap, "XP3: index body truncated");
            goto io_fail;
        }
        idx_len = (size_t)stored_len;
    } else {
        uint8_t origbuf[8];
        if (read_exact(arc->fp, origbuf, sizeof(origbuf)) != 0) {
            set_err(err, err_cap, "XP3: index original size missing");
            goto io_fail;
        }
        uint64_t orig_len = rd64(origbuf);
        if (orig_len == 0U || orig_len > XP3_MAX_INDEX_BYTES) {
            set_err(err, err_cap, "XP3: index original size out of range");
            goto corrupt;
        }
        uint8_t *comp = (uint8_t *)malloc((size_t)stored_len);
        if (!comp) {
            set_err(err, err_cap, "XP3: out of memory for compressed index");
            goto nomem;
        }
        if (read_exact(arc->fp, comp, (size_t)stored_len) != 0) {
            free(comp);
            set_err(err, err_cap, "XP3: compressed index truncated");
            goto io_fail;
        }
        size_t out_len = 0U;
        void *raw = tinfl_decompress_mem_to_heap(comp, (size_t)stored_len,
                                                 &out_len,
                                                 TINFL_FLAG_PARSE_ZLIB_HEADER);
        free(comp);
        if (!raw || out_len != (size_t)orig_len) {
            free(raw);
            set_err(err, err_cap, "XP3: index zlib inflate failed");
            goto corrupt;
        }
        idx = (uint8_t *)raw;
        idx_len = out_len;
    }

    int rc = parse_index(arc, idx, idx_len, err, err_cap);
    free(idx);
    if (rc != XP3_OK) {
        xp3_close(arc);
        return rc;
    }
    return XP3_OK;

nomem:
    xp3_close(arc);
    return XP3_ERR_NOMEM;
corrupt:
    xp3_close(arc);
    return XP3_ERR_CORRUPT;
encrypted:
    xp3_close(arc);
    return XP3_ERR_ENCRYPTED;
bad_magic:
    xp3_close(arc);
    return XP3_ERR_MAGIC;
io_fail:
    xp3_close(arc);
    return XP3_ERR_IO;
}

void xp3_close(xp3_archive_t *arc)
{
    if (!arc) {
        return;
    }
    for (size_t i = 0U; i < arc->entry_count; i++) {
        free_entry_contents(&arc->entries[i]);
    }
    free(arc->entries);
    if (arc->fp) {
        fclose(arc->fp);
    }
    memset(arc, 0, sizeof(*arc));
}

size_t xp3_count(const xp3_archive_t *arc)
{
    return arc ? arc->entry_count : 0U;
}

const xp3_entry_t *xp3_entry_at(const xp3_archive_t *arc, size_t index)
{
    return (arc && index < arc->entry_count) ? &arc->entries[index] : NULL;
}

const xp3_entry_t *xp3_find(const xp3_archive_t *arc, const char *name)
{
    if (!arc || !name) {
        return NULL;
    }
    const char *want = skip_dot_slash(name);
    for (size_t i = 0U; i < arc->entry_count; i++) {
        const char *have = skip_dot_slash(arc->entries[i].name);
        if (ascii_ieq(have, want, true)) {
            return &arc->entries[i];
        }
    }
    return NULL;
}

bool xp3_entry_is_encrypted(const xp3_entry_t *e)
{
    if (!e) {
        return false;
    }
    if ((e->info_flags & 0x80000000U) != 0U) {
        return true;
    }
    for (size_t i = 0U; i < e->segment_count; i++) {
        uint32_t f = e->segments[i].flags;
        if ((f & 0x7U) != 0U && (f & 0x7U) != 1U) {
            return true;
        }
    }
    return false;
}

int64_t xp3_entry_read(xp3_archive_t *arc, const xp3_entry_t *e,
                       void *dst, size_t max_bytes)
{
    if (!arc || !arc->fp || !e) {
        return XP3_ERR_ARG;
    }
    if (xp3_entry_is_encrypted(e)) {
        return XP3_ERR_ENCRYPTED;
    }
    if (e->orig_size > (uint64_t)max_bytes) {
        return XP3_ERR_CORRUPT;
    }
    uint8_t *out = (uint8_t *)dst;
    uint64_t written = 0U;

    for (size_t i = 0U; i < e->segment_count; i++) {
        const xp3_segment_t *seg = &e->segments[i];
        if (seg->offset > arc->file_size ||
            seg->comp_size > arc->file_size - seg->offset) {
            return XP3_ERR_CORRUPT;
        }
        if (seg->orig_size > (uint64_t)SIZE_MAX ||
            seg->comp_size > (uint64_t)SIZE_MAX) {
            return XP3_ERR_CORRUPT;
        }
        if (!seg->compressed && seg->comp_size != seg->orig_size) {
            return XP3_ERR_CORRUPT;
        }
        if (written + seg->orig_size > (uint64_t)max_bytes) {
            return XP3_ERR_CORRUPT;
        }
        if (seek_abs(arc->fp, seg->offset) != 0) {
            return XP3_ERR_IO;
        }
        if (seg->compressed) {
            if (seg->comp_size == 0U) {
                return XP3_ERR_CORRUPT;
            }
            uint8_t *comp = (uint8_t *)malloc((size_t)seg->comp_size);
            if (!comp) {
                return XP3_ERR_NOMEM;
            }
            if (read_exact(arc->fp, comp, (size_t)seg->comp_size) != 0) {
                free(comp);
                return XP3_ERR_IO;
            }
            size_t out_len = 0U;
            void *raw = tinfl_decompress_mem_to_heap(
                comp, (size_t)seg->comp_size, &out_len,
                TINFL_FLAG_PARSE_ZLIB_HEADER);
            free(comp);
            /* A valid empty stream may return NULL with out_len == 0. */
            if (out_len != (size_t)seg->orig_size ||
                (out_len > 0U && raw == NULL)) {
                free(raw);
                return XP3_ERR_CORRUPT;
            }
            if (out_len > 0U) {
                memcpy(out + written, raw, out_len);
            }
            free(raw);
        } else {
            if (seg->orig_size > 0U &&
                read_exact(arc->fp, out + written, (size_t)seg->orig_size) != 0) {
                return XP3_ERR_IO;
            }
        }
        written += seg->orig_size;
    }
    return (int64_t)written;
}

int64_t xp3_entry_read_alloc(xp3_archive_t *arc, const xp3_entry_t *e,
                             uint8_t **out, size_t max_bytes)
{
    if (!arc || !e || !out) {
        return XP3_ERR_ARG;
    }
    *out = NULL;
    if (e->orig_size > (uint64_t)max_bytes || e->orig_size > (uint64_t)SIZE_MAX) {
        return XP3_ERR_CORRUPT;
    }
    size_t size = (size_t)e->orig_size;
    uint8_t *buf = (uint8_t *)malloc(size ? size : 1U);
    if (!buf) {
        return XP3_ERR_NOMEM;
    }
    int64_t n = xp3_entry_read(arc, e, buf, size);
    if (n < 0) {
        free(buf);
        return n;
    }
    *out = buf;
    return n;
}
