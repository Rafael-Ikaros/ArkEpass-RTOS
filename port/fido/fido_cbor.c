#include "fido_cbor.h"

#include <string.h>

#define FIDO_CBOR_MAX_DEPTH 16

void fido_cbor_enc_init(fido_cbor_enc_t *e, uint8_t *buf, size_t cap)
{
    if (!e) return;
    e->buf = buf;
    e->cap = cap;
    e->len = 0;
    e->err = (buf == NULL && cap > 0);
}

static bool enc_put_bytes(fido_cbor_enc_t *e, const uint8_t *src, size_t n)
{
    if (!e || e->err) return false;
    if (n == 0U) return true;
    if (!e->buf || !src || n > e->cap - e->len) {
        e->err = true;
        return false;
    }
    memcpy(e->buf + e->len, src, n);
    e->len += n;
    return true;
}

static bool enc_put_head(fido_cbor_enc_t *e, uint8_t major, uint64_t val)
{
    uint8_t tmp[9];
    size_t n = 0;
    uint8_t prefix = (uint8_t)((major & 0x07U) << 5);

    if (val < 24ULL) {
        tmp[0] = (uint8_t)(prefix | (uint8_t)val);
        n = 1;
    } else if (val <= 0xFFULL) {
        tmp[0] = (uint8_t)(prefix | 24U);
        tmp[1] = (uint8_t)val;
        n = 2;
    } else if (val <= 0xFFFFULL) {
        tmp[0] = (uint8_t)(prefix | 25U);
        tmp[1] = (uint8_t)(val >> 8);
        tmp[2] = (uint8_t)val;
        n = 3;
    } else if (val <= 0xFFFFFFFFULL) {
        tmp[0] = (uint8_t)(prefix | 26U);
        tmp[1] = (uint8_t)(val >> 24);
        tmp[2] = (uint8_t)(val >> 16);
        tmp[3] = (uint8_t)(val >> 8);
        tmp[4] = (uint8_t)val;
        n = 5;
    } else {
        tmp[0] = (uint8_t)(prefix | 27U);
        tmp[1] = (uint8_t)(val >> 56);
        tmp[2] = (uint8_t)(val >> 48);
        tmp[3] = (uint8_t)(val >> 40);
        tmp[4] = (uint8_t)(val >> 32);
        tmp[5] = (uint8_t)(val >> 24);
        tmp[6] = (uint8_t)(val >> 16);
        tmp[7] = (uint8_t)(val >> 8);
        tmp[8] = (uint8_t)val;
        n = 9;
    }
    return enc_put_bytes(e, tmp, n);
}

bool fido_cbor_enc_uint(fido_cbor_enc_t *e, uint64_t val)
{
    return enc_put_head(e, FIDO_CBOR_MAJOR_UINT, val);
}

bool fido_cbor_enc_nint(fido_cbor_enc_t *e, int64_t val)
{
    if (!e || e->err || val >= 0) {
        if (e) e->err = true;
        return false;
    }
    /* RFC 8949: major type 1 encodes -1 - arg */
    uint64_t arg = (uint64_t)(-(val + 1));
    return enc_put_head(e, FIDO_CBOR_MAJOR_NINT, arg);
}

bool fido_cbor_enc_int(fido_cbor_enc_t *e, int64_t val)
{
    if (val >= 0) {
        return fido_cbor_enc_uint(e, (uint64_t)val);
    }
    return fido_cbor_enc_nint(e, val);
}

bool fido_cbor_enc_bytes(fido_cbor_enc_t *e, const uint8_t *data, size_t len)
{
    if (!enc_put_head(e, FIDO_CBOR_MAJOR_BYTES, (uint64_t)len)) {
        return false;
    }
    return enc_put_bytes(e, data, len);
}

bool fido_cbor_enc_text_len(fido_cbor_enc_t *e, const char *str, size_t len)
{
    if (!enc_put_head(e, FIDO_CBOR_MAJOR_TEXT, (uint64_t)len)) {
        return false;
    }
    return enc_put_bytes(e, (const uint8_t *)str, len);
}

bool fido_cbor_enc_text(fido_cbor_enc_t *e, const char *str)
{
    if (!str) str = "";
    return fido_cbor_enc_text_len(e, str, strlen(str));
}

bool fido_cbor_enc_array(fido_cbor_enc_t *e, size_t count)
{
    return enc_put_head(e, FIDO_CBOR_MAJOR_ARRAY, (uint64_t)count);
}

bool fido_cbor_enc_map(fido_cbor_enc_t *e, size_t count)
{
    return enc_put_head(e, FIDO_CBOR_MAJOR_MAP, (uint64_t)count);
}

bool fido_cbor_enc_bool(fido_cbor_enc_t *e, bool val)
{
    uint8_t b = val ? 0xF5U : 0xF4U;
    return enc_put_bytes(e, &b, 1);
}

bool fido_cbor_enc_raw(fido_cbor_enc_t *e, const uint8_t *raw, size_t len)
{
    return enc_put_bytes(e, raw, len);
}

/* ---- Decoder ---- */

void fido_cbor_dec_init(fido_cbor_dec_t *d, const uint8_t *buf, size_t len)
{
    if (!d) return;
    d->buf = buf;
    d->len = buf ? len : 0;
    d->pos = 0;
}

int fido_cbor_dec_peek_type(const fido_cbor_dec_t *d)
{
    if (!d || !d->buf || d->pos >= d->len) return -1;
    return (int)((d->buf[d->pos] >> 5) & 0x07U);
}

static bool dec_read_head(fido_cbor_dec_t *d, uint8_t *out_major, uint64_t *out_val)
{
    if (!d || !d->buf || d->pos >= d->len) return false;
    size_t save = d->pos;
    uint8_t ib = d->buf[d->pos++];
    uint8_t major = (uint8_t)((ib >> 5) & 0x07U);
    uint8_t ai = (uint8_t)(ib & 0x1FU);
    uint64_t val = 0;

    if (ai < 24U) {
        val = ai;
    } else if (ai == 24U) {
        if (d->len - d->pos < 1U) { d->pos = save; return false; }
        val = d->buf[d->pos++];
    } else if (ai == 25U) {
        if (d->len - d->pos < 2U) { d->pos = save; return false; }
        val = ((uint64_t)d->buf[d->pos] << 8) | (uint64_t)d->buf[d->pos + 1];
        d->pos += 2;
    } else if (ai == 26U) {
        if (d->len - d->pos < 4U) { d->pos = save; return false; }
        val = ((uint64_t)d->buf[d->pos] << 24) |
              ((uint64_t)d->buf[d->pos + 1] << 16) |
              ((uint64_t)d->buf[d->pos + 2] << 8) |
              (uint64_t)d->buf[d->pos + 3];
        d->pos += 4;
    } else if (ai == 27U) {
        if (d->len - d->pos < 8U) { d->pos = save; return false; }
        for (int i = 0; i < 8; i++) {
            val = (val << 8) | (uint64_t)d->buf[d->pos + (size_t)i];
        }
        d->pos += 8;
    } else {
        /* Indefinite length (31) and reserved additional info (28..30) rejected in CTAP2 */
        d->pos = save;
        return false;
    }

    if (out_major) *out_major = major;
    if (out_val) *out_val = val;
    return true;
}

bool fido_cbor_dec_uint(fido_cbor_dec_t *d, uint64_t *out)
{
    size_t save = d ? d->pos : 0;
    uint8_t major = 0;
    uint64_t val = 0;
    if (!dec_read_head(d, &major, &val) || major != FIDO_CBOR_MAJOR_UINT) {
        if (d) d->pos = save;
        return false;
    }
    if (out) *out = val;
    return true;
}

bool fido_cbor_dec_int(fido_cbor_dec_t *d, int64_t *out)
{
    size_t save = d ? d->pos : 0;
    uint8_t major = 0;
    uint64_t val = 0;
    if (!dec_read_head(d, &major, &val)) {
        if (d) d->pos = save;
        return false;
    }
    if (major == FIDO_CBOR_MAJOR_UINT) {
        if (val > (uint64_t)INT64_MAX) {
            d->pos = save;
            return false;
        }
        if (out) *out = (int64_t)val;
        return true;
    }
    if (major == FIDO_CBOR_MAJOR_NINT) {
        if (val > (uint64_t)INT64_MAX) {
            d->pos = save;
            return false;
        }
        if (out) *out = -1 - (int64_t)val;
        return true;
    }
    d->pos = save;
    return false;
}

bool fido_cbor_dec_bytes(fido_cbor_dec_t *d, const uint8_t **out_ptr, size_t *out_len)
{
    size_t save = d ? d->pos : 0;
    uint8_t major = 0;
    uint64_t blen = 0;
    if (!dec_read_head(d, &major, &blen) || major != FIDO_CBOR_MAJOR_BYTES) {
        if (d) d->pos = save;
        return false;
    }
    if (blen > (uint64_t)(d->len - d->pos)) {
        d->pos = save;
        return false;
    }
    if (out_ptr) *out_ptr = d->buf + d->pos;
    if (out_len) *out_len = (size_t)blen;
    d->pos += (size_t)blen;
    return true;
}

bool fido_cbor_dec_text(fido_cbor_dec_t *d, const char **out_ptr, size_t *out_len)
{
    size_t save = d ? d->pos : 0;
    uint8_t major = 0;
    uint64_t tlen = 0;
    if (!dec_read_head(d, &major, &tlen) || major != FIDO_CBOR_MAJOR_TEXT) {
        if (d) d->pos = save;
        return false;
    }
    if (tlen > (uint64_t)(d->len - d->pos)) {
        d->pos = save;
        return false;
    }
    if (out_ptr) *out_ptr = (const char *)(d->buf + d->pos);
    if (out_len) *out_len = (size_t)tlen;
    d->pos += (size_t)tlen;
    return true;
}

bool fido_cbor_dec_text_copy(fido_cbor_dec_t *d, char *dst, size_t dst_cap)
{
    const char *p = NULL;
    size_t n = 0;
    if (!dst || dst_cap == 0U || !fido_cbor_dec_text(d, &p, &n)) {
        return false;
    }
    size_t cp = (n < dst_cap - 1U) ? n : (dst_cap - 1U);
    if (cp > 0U) memcpy(dst, p, cp);
    dst[cp] = '\0';
    return true;
}

bool fido_cbor_dec_array(fido_cbor_dec_t *d, size_t *out_count)
{
    size_t save = d ? d->pos : 0;
    uint8_t major = 0;
    uint64_t cnt = 0;
    if (!dec_read_head(d, &major, &cnt) || major != FIDO_CBOR_MAJOR_ARRAY || cnt > (uint64_t)SIZE_MAX) {
        if (d) d->pos = save;
        return false;
    }
    if (out_count) *out_count = (size_t)cnt;
    return true;
}

bool fido_cbor_dec_map(fido_cbor_dec_t *d, size_t *out_count)
{
    size_t save = d ? d->pos : 0;
    uint8_t major = 0;
    uint64_t cnt = 0;
    if (!dec_read_head(d, &major, &cnt) || major != FIDO_CBOR_MAJOR_MAP || cnt > (uint64_t)SIZE_MAX) {
        if (d) d->pos = save;
        return false;
    }
    if (out_count) *out_count = (size_t)cnt;
    return true;
}

bool fido_cbor_dec_bool(fido_cbor_dec_t *d, bool *out)
{
    if (!d || !d->buf || d->pos >= d->len) return false;
    uint8_t b = d->buf[d->pos];
    if (b == 0xF4U) {
        d->pos++;
        if (out) *out = false;
        return true;
    }
    if (b == 0xF5U) {
        d->pos++;
        if (out) *out = true;
        return true;
    }
    return false;
}

static bool dec_skip_depth(fido_cbor_dec_t *d, int depth)
{
    if (!d || !d->buf || d->pos >= d->len || depth > FIDO_CBOR_MAX_DEPTH) {
        return false;
    }
    size_t save = d->pos;
    uint8_t major = 0;
    uint64_t val = 0;
    if (!dec_read_head(d, &major, &val)) {
        d->pos = save;
        return false;
    }
    switch (major) {
    case FIDO_CBOR_MAJOR_UINT:
    case FIDO_CBOR_MAJOR_NINT:
    case FIDO_CBOR_MAJOR_SIMPLE:
        return true;
    case FIDO_CBOR_MAJOR_BYTES:
    case FIDO_CBOR_MAJOR_TEXT:
        if (val > (uint64_t)(d->len - d->pos)) {
            d->pos = save;
            return false;
        }
        d->pos += (size_t)val;
        return true;
    case FIDO_CBOR_MAJOR_ARRAY:
        if (val > (uint64_t)(d->len - d->pos)) {
            d->pos = save;
            return false;
        }
        for (uint64_t i = 0; i < val; i++) {
            if (!dec_skip_depth(d, depth + 1)) {
                d->pos = save;
                return false;
            }
        }
        return true;
    case FIDO_CBOR_MAJOR_MAP:
        if (val > (uint64_t)(d->len - d->pos) / 2ULL) {
            d->pos = save;
            return false;
        }
        for (uint64_t i = 0; i < val; i++) {
            if (!dec_skip_depth(d, depth + 1) || !dec_skip_depth(d, depth + 1)) {
                d->pos = save;
                return false;
            }
        }
        return true;
    case FIDO_CBOR_MAJOR_TAG:
        if (!dec_skip_depth(d, depth + 1)) {
            d->pos = save;
            return false;
        }
        return true;
    default:
        d->pos = save;
        return false;
    }
}

bool fido_cbor_dec_skip(fido_cbor_dec_t *d)
{
    return dec_skip_depth(d, 0);
}

bool fido_cbor_dec_item_raw(fido_cbor_dec_t *d, const uint8_t **out_ptr, size_t *out_len)
{
    if (!d || !d->buf || d->pos >= d->len) return false;
    size_t start = d->pos;
    if (!fido_cbor_dec_skip(d)) return false;
    if (out_ptr) *out_ptr = d->buf + start;
    if (out_len) *out_len = d->pos - start;
    return true;
}
