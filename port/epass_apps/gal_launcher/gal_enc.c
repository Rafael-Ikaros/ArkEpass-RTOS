/* ArkEPass GalLauncher - text encoding helpers. */
#include "gal_enc.h"

#include <stdlib.h>
#include <string.h>

#include "gal_enc_tables.h"

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
    size_t invalid;
    size_t doublebyte;
    size_t halfwidth;
    int    failed;
} enc_out_t;

static int out_reserve(enc_out_t *o, size_t extra)
{
    if (o->len + extra + 1U > o->cap) {
        size_t ncap = o->cap ? o->cap : 256U;
        while (ncap < o->len + extra + 1U) {
            ncap *= 2U;
        }
        char *nb = (char *)realloc(o->buf, ncap);
        if (!nb) {
            o->failed = 1;
            return -1;
        }
        o->buf = nb;
        o->cap = ncap;
    }
    return 0;
}

static void out_cp(enc_out_t *o, uint32_t cp)
{
    char tmp[4];
    size_t n = 0U;
    if (cp < 0x80U) {
        tmp[n++] = (char)cp;
    } else if (cp < 0x800U) {
        tmp[n++] = (char)(0xC0U | (cp >> 6));
        tmp[n++] = (char)(0x80U | (cp & 0x3FU));
    } else if (cp < 0x10000U) {
        tmp[n++] = (char)(0xE0U | (cp >> 12));
        tmp[n++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        tmp[n++] = (char)(0x80U | (cp & 0x3FU));
    } else {
        tmp[n++] = (char)(0xF0U | (cp >> 18));
        tmp[n++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
        tmp[n++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
        tmp[n++] = (char)(0x80U | (cp & 0x3FU));
    }
    if (out_reserve(o, n) != 0) {
        return;
    }
    memcpy(o->buf + o->len, tmp, n);
    o->len += n;
}

static void out_bytes(enc_out_t *o, const void *p, size_t n)
{
    if (out_reserve(o, n) != 0) {
        return;
    }
    memcpy(o->buf + o->len, p, n);
    o->len += n;
}

static int is_valid_utf8(const uint8_t *s, size_t n)
{
    size_t i = 0U;
    while (i < n) {
        uint8_t c = s[i];
        size_t need;
        if (c < 0x80U) {
            i++;
            continue;
        } else if ((c & 0xE0U) == 0xC0U) {
            need = 1U;
            if (c < 0xC2U) return 0;
        } else if ((c & 0xF0U) == 0xE0U) {
            need = 2U;
        } else if ((c & 0xF8U) == 0xF0U) {
            need = 3U;
            if (c > 0xF4U) return 0;
        } else {
            return 0;
        }
        if (i + need >= n) {
            return 0;
        }
        for (size_t k = 1U; k <= need; k++) {
            if ((s[i + k] & 0xC0U) != 0x80U) {
                return 0;
            }
        }
        i += need + 1U;
    }
    return 1;
}

static int sjis_trail_index(uint8_t t)
{
    if (t >= 0x40U && t <= 0x7EU) return (int)(t - 0x40U);
    if (t >= 0x80U && t <= 0xFCU) return 63 + (int)(t - 0x80U);
    return -1;
}

static int sjis_lead_index(uint8_t l)
{
    if (l >= 0x81U && l <= 0x9FU) return (int)(l - 0x81U);
    if (l >= 0xE0U && l <= 0xEAU) return 31 + (int)(l - 0xE0U);
    return -1;
}

static int gbk_trail_index(uint8_t t)
{
    if (t >= 0x40U && t <= 0x7EU) return (int)(t - 0x40U);
    if (t >= 0x80U && t <= 0xFEU) return 63 + (int)(t - 0x80U);
    return -1;
}

/* Convert SJIS bytes. Returns number of invalid sequences. */
static size_t decode_sjis(const uint8_t *s, size_t n, enc_out_t *o)
{
    size_t i = 0U;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80U) {
            out_cp(o, c);
            i++;
        } else if (c >= 0xA1U && c <= 0xDFU) {
            out_cp(o, 0xFF61U + (uint32_t)(c - 0xA1U));
            o->halfwidth++;
            i++;
        } else {
            int li = sjis_lead_index(c);
            int ti = (i + 1U < n) ? sjis_trail_index(s[i + 1U]) : -1;
            if (li >= 0 && ti >= 0) {
                uint16_t u = gal_sjis_table[li][ti];
                if (u != 0U) {
                    out_cp(o, u);
                    o->doublebyte++;
                    i += 2U;
                    continue;
                }
            }
            o->invalid++;
            out_cp(o, '?');
            i++;
        }
    }
    return o->invalid;
}

static size_t decode_gbk(const uint8_t *s, size_t n, enc_out_t *o)
{
    size_t i = 0U;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80U) {
            out_cp(o, c);
            i++;
        } else if (c >= 0x81U && c <= 0xFEU && i + 1U < n) {
            int ti = gbk_trail_index(s[i + 1U]);
            if (ti >= 0) {
                uint16_t u = gal_gbk_table[c - 0x81U][ti];
                if (u != 0U) {
                    out_cp(o, u);
                    o->doublebyte++;
                    i += 2U;
                    continue;
                }
            }
            o->invalid++;
            out_cp(o, '?');
            i += 2U;
        } else {
            o->invalid++;
            out_cp(o, '?');
            i++;
        }
    }
    return o->invalid;
}

char *gal_decode_to_utf8(const uint8_t *src, size_t len, gal_encoding_t hint,
                         size_t *out_len)
{
    if (out_len) *out_len = 0U;
    if (!src && len) return NULL;

    /* BOM handling applies for AUTO. */
    if (hint == GAL_ENC_AUTO && len >= 3U && src[0] == 0xEFU &&
        src[1] == 0xBBU && src[2] == 0xBFU) {
        src += 3U;
        len -= 3U;
        hint = GAL_ENC_UTF8;
    }
    if (hint == GAL_ENC_AUTO && len >= 2U && src[0] == 0xFFU && src[1] == 0xFEU) {
        return gal_utf16_to_utf8(src + 2U, len - 2U, 0, out_len);
    }
    if (hint == GAL_ENC_AUTO && len >= 2U && src[0] == 0xFEU && src[1] == 0xFFU) {
        return gal_utf16_to_utf8(src + 2U, len - 2U, 1, out_len);
    }

    if (hint == GAL_ENC_AUTO) {
        hint = gal_detect_encoding(src, len);
    }

    if (hint == GAL_ENC_UTF8) {
        char *dst = (char *)malloc(len + 1U);
        if (!dst) return NULL;
        memcpy(dst, src, len);
        dst[len] = '\0';
        if (out_len) *out_len = len;
        return dst;
    }

    enc_out_t o;
    memset(&o, 0, sizeof(o));
    if (hint == GAL_ENC_GBK) {
        decode_gbk(src, len, &o);
    } else {
        decode_sjis(src, len, &o);
    }
    if (o.failed) {
        free(o.buf);
        return NULL;
    }
    if (out_reserve(&o, 0U) != 0) {
        free(o.buf);
        return NULL;
    }
    o.buf[o.len] = '\0';
    if (out_len) *out_len = o.len;
    return o.buf;
}

gal_encoding_t gal_detect_encoding(const uint8_t *src, size_t len)
{
    if (len >= 3U && src[0] == 0xEFU && src[1] == 0xBBU && src[2] == 0xBFU) {
        return GAL_ENC_UTF8;
    }
    if (len >= 2U && ((src[0] == 0xFFU && src[1] == 0xFEU) ||
                      (src[0] == 0xFEU && src[1] == 0xFFU))) {
        return GAL_ENC_UTF8; /* decoded as UTF-16 by gal_decode_to_utf8 */
    }
    if (is_valid_utf8(src, len)) {
        return GAL_ENC_UTF8;
    }
    enc_out_t pj, pg;
    memset(&pj, 0, sizeof(pj));
    memset(&pg, 0, sizeof(pg));
    decode_sjis(src, len, &pj);
    decode_gbk(src, len, &pg);
    size_t bad_s = pj.invalid, bad_g = pg.invalid;
    size_t hw = pj.halfwidth, db = pj.doublebyte;
    free(pj.buf);
    free(pg.buf);
    if (bad_s < bad_g) return GAL_ENC_SJIS;
    if (bad_g < bad_s) return GAL_ENC_GBK;
    /* Both decoders accept the bytes. GBK text frequently maps to runs of
       0xA1-0xDF, which Shift-JIS treats as single half-width katakana; real
       Japanese text is dominated by double-byte kana/kanji. */
    if (hw >= 2U && hw > db) return GAL_ENC_GBK;
    return GAL_ENC_SJIS;
}

char *gal_utf16_to_utf8(const uint8_t *src, size_t len, int big_endian,
                        size_t *out_len)
{
    if (out_len) *out_len = 0U;
    if (!src) return NULL;
    enc_out_t o;
    memset(&o, 0, sizeof(o));
    size_t units = len / 2U;
    for (size_t i = 0U; i < units; i++) {
        uint16_t c = big_endian
            ? (uint16_t)(((uint16_t)src[i * 2U] << 8) | src[i * 2U + 1U])
            : (uint16_t)((uint16_t)src[i * 2U] | ((uint16_t)src[i * 2U + 1U] << 8));
        uint32_t cp = c;
        if (c >= 0xD800U && c <= 0xDBFFU && i + 1U < units) {
            uint16_t c2 = big_endian
                ? (uint16_t)(((uint16_t)src[(i + 1U) * 2U] << 8) | src[(i + 1U) * 2U + 1U])
                : (uint16_t)((uint16_t)src[(i + 1U) * 2U] | ((uint16_t)src[(i + 1U) * 2U + 1U] << 8));
            if (c2 >= 0xDC00U && c2 <= 0xDFFFU) {
                cp = 0x10000UL + (((uint32_t)c - 0xD800UL) << 10) +
                     ((uint32_t)c2 - 0xDC00UL);
                i++;
            } else {
                cp = 0xFFFDU;
            }
        } else if (c >= 0xDC00U && c <= 0xDFFFU) {
            cp = 0xFFFDU;
        }
        if (cp != 0U) {
            out_cp(&o, cp);
        }
    }
    if (o.failed) {
        free(o.buf);
        return NULL;
    }
    if (out_reserve(&o, 0U) != 0) {
        free(o.buf);
        return NULL;
    }
    o.buf[o.len] = '\0';
    if (out_len) *out_len = o.len;
    return o.buf;
}
