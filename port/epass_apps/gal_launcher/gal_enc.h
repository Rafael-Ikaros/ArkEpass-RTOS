/* ArkEPass GalLauncher - text encoding helpers (UTF-8/UTF-16/SJIS/GBK). */
#ifndef EPASS_GAL_ENC_H
#define EPASS_GAL_ENC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GAL_ENC_AUTO = 0,
    GAL_ENC_UTF8,
    GAL_ENC_SJIS,
    GAL_ENC_GBK
} gal_encoding_t;

/* Decode any supported text encoding to a NUL-terminated UTF-8 buffer.
 * Returns a malloc'd string or NULL. *out_len receives byte length. */
char *gal_decode_to_utf8(const uint8_t *src, size_t len, gal_encoding_t hint,
                         size_t *out_len);
gal_encoding_t gal_detect_encoding(const uint8_t *src, size_t len);

/* Convert UTF-16LE/BE buffers (no BOM required) to UTF-8. */
char *gal_utf16_to_utf8(const uint8_t *src, size_t len, int big_endian,
                        size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* EPASS_GAL_ENC_H */
