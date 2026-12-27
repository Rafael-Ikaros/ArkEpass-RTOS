#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Lightweight, zero-allocation Canonical CBOR (RFC 8949 / CTAP2) encoder & decoder.
 * Strict bounds checks guarantee zero out-of-bounds reads or writes.
 */

#define FIDO_CBOR_MAJOR_UINT   0
#define FIDO_CBOR_MAJOR_NINT   1
#define FIDO_CBOR_MAJOR_BYTES  2
#define FIDO_CBOR_MAJOR_TEXT   3
#define FIDO_CBOR_MAJOR_ARRAY  4
#define FIDO_CBOR_MAJOR_MAP    5
#define FIDO_CBOR_MAJOR_TAG    6
#define FIDO_CBOR_MAJOR_SIMPLE 7

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    bool     err;
} fido_cbor_enc_t;

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         pos;
} fido_cbor_dec_t;

/* ---- Encoder ---- */
void fido_cbor_enc_init(fido_cbor_enc_t *e, uint8_t *buf, size_t cap);
bool fido_cbor_enc_uint(fido_cbor_enc_t *e, uint64_t val);
bool fido_cbor_enc_nint(fido_cbor_enc_t *e, int64_t val); /* val must be < 0 */
bool fido_cbor_enc_int(fido_cbor_enc_t *e, int64_t val);
bool fido_cbor_enc_bytes(fido_cbor_enc_t *e, const uint8_t *data, size_t len);
bool fido_cbor_enc_text(fido_cbor_enc_t *e, const char *str);
bool fido_cbor_enc_text_len(fido_cbor_enc_t *e, const char *str, size_t len);
bool fido_cbor_enc_array(fido_cbor_enc_t *e, size_t count);
bool fido_cbor_enc_map(fido_cbor_enc_t *e, size_t count);
bool fido_cbor_enc_bool(fido_cbor_enc_t *e, bool val);
bool fido_cbor_enc_raw(fido_cbor_enc_t *e, const uint8_t *raw, size_t len);

/* ---- Decoder ---- */
void fido_cbor_dec_init(fido_cbor_dec_t *d, const uint8_t *buf, size_t len);
int  fido_cbor_dec_peek_type(const fido_cbor_dec_t *d);
bool fido_cbor_dec_uint(fido_cbor_dec_t *d, uint64_t *out);
bool fido_cbor_dec_int(fido_cbor_dec_t *d, int64_t *out);
bool fido_cbor_dec_bytes(fido_cbor_dec_t *d, const uint8_t **out_ptr, size_t *out_len);
bool fido_cbor_dec_text(fido_cbor_dec_t *d, const char **out_ptr, size_t *out_len);
bool fido_cbor_dec_text_copy(fido_cbor_dec_t *d, char *dst, size_t dst_cap);
bool fido_cbor_dec_array(fido_cbor_dec_t *d, size_t *out_count);
bool fido_cbor_dec_map(fido_cbor_dec_t *d, size_t *out_count);
bool fido_cbor_dec_bool(fido_cbor_dec_t *d, bool *out);
bool fido_cbor_dec_skip(fido_cbor_dec_t *d);
bool fido_cbor_dec_item_raw(fido_cbor_dec_t *d, const uint8_t **out_ptr, size_t *out_len);

#ifdef __cplusplus
}
#endif
