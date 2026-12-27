#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Pure-C RFC 9106 Argon2id v1.3 (type=2, version=0x13) & RFC 7693 BLAKE2b
 *  - Zero external crypto dependencies (only mbedtls_platform_zeroize for RAM scrubbing)
 *  - Single-threaded low-stack implementation (supports parallelism p >= 1 sequentially)
 *  - Heap-allocates m_cost working blocks and unconditionally zeroizes before free()
 */

#define FIDO_ARGON2_OK          0
#define FIDO_ARGON2_ERR_PARAM   (-1)
#define FIDO_ARGON2_ERR_MEMORY  (-2)

/* Extended Argon2id v1.3 with optional secret key (K) and associated data (X) per RFC 9106 */
int fido_argon2id_raw_ext(const uint8_t *pwd, size_t pwd_len,
                          const uint8_t *salt, size_t salt_len,
                          const uint8_t *secret, size_t secret_len,
                          const uint8_t *ad, size_t ad_len,
                          uint32_t t_cost, uint32_t m_cost_kib, uint32_t parallelism,
                          uint8_t *out, size_t out_len);

/* Standard Argon2id v1.3 raw hash (no secret/AD) */
int fido_argon2id_raw(const uint8_t *pwd, size_t pwd_len,
                      const uint8_t *salt, size_t salt_len,
                      uint32_t t_cost, uint32_t m_cost_kib, uint32_t parallelism,
                      uint8_t *out, size_t out_len);

#ifdef __cplusplus
}
#endif
