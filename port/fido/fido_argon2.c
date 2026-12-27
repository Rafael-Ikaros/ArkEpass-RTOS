#include "fido_argon2.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "mbedtls/platform_util.h"

/* ============================================================================
 * RFC 7693 BLAKE2b (1..64 byte unkeyed digest)
 * ============================================================================ */

#define B2B_BLOCK_BYTES 128U
#define B2B_OUT_MAX     64U

typedef struct {
    uint64_t h[8];
    uint64_t t[2];
    uint64_t f[2];
    uint8_t  buf[B2B_BLOCK_BYTES];
    size_t   buflen;
    size_t   outlen;
} b2b_state_t;

static const uint64_t k_b2b_iv[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
    0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
    0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
};

static const uint8_t k_b2b_sigma[12][16] = {
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
    { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
    {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
    {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
    {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
    { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
    { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
    {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
    { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 },
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 }
};

static inline uint64_t rotr64(uint64_t x, unsigned n)
{
    return (x >> n) | (x << (64U - n));
}

static inline uint64_t load_le64(const uint8_t *p)
{
    return ((uint64_t)p[0])       | ((uint64_t)p[1] << 8)  |
           ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

static inline void store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline void store_le64(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
    p[4] = (uint8_t)((v >> 32) & 0xFFU);
    p[5] = (uint8_t)((v >> 40) & 0xFFU);
    p[6] = (uint8_t)((v >> 48) & 0xFFU);
    p[7] = (uint8_t)((v >> 56) & 0xFFU);
}

#define B2B_G(r, i, a, b, c, d) do {                       \
    a = a + b + m[k_b2b_sigma[(r)][2 * (i) + 0]];          \
    d = rotr64(d ^ a, 32);                                 \
    c = c + d;                                             \
    b = rotr64(b ^ c, 24);                                 \
    a = a + b + m[k_b2b_sigma[(r)][2 * (i) + 1]];          \
    d = rotr64(d ^ a, 16);                                 \
    c = c + d;                                             \
    b = rotr64(b ^ c, 63);                                 \
} while (0)

static void b2b_compress(b2b_state_t *S, const uint8_t block[B2B_BLOCK_BYTES])
{
    uint64_t m[16];
    uint64_t v[16];

    for (int i = 0; i < 16; i++) {
        m[i] = load_le64(block + (size_t)i * 8U);
    }
    for (int i = 0; i < 8; i++) {
        v[i]     = S->h[i];
        v[i + 8] = k_b2b_iv[i];
    }
    v[12] ^= S->t[0];
    v[13] ^= S->t[1];
    v[14] ^= S->f[0];
    v[15] ^= S->f[1];

    for (int r = 0; r < 12; r++) {
        B2B_G(r, 0, v[0], v[4], v[8],  v[12]);
        B2B_G(r, 1, v[1], v[5], v[9],  v[13]);
        B2B_G(r, 2, v[2], v[6], v[10], v[14]);
        B2B_G(r, 3, v[3], v[7], v[11], v[15]);
        B2B_G(r, 4, v[0], v[5], v[10], v[15]);
        B2B_G(r, 5, v[1], v[6], v[11], v[12]);
        B2B_G(r, 6, v[2], v[7], v[8],  v[13]);
        B2B_G(r, 7, v[3], v[4], v[9],  v[14]);
    }

    for (int i = 0; i < 8; i++) {
        S->h[i] ^= v[i] ^ v[i + 8];
    }
}

static void b2b_inc_counter(b2b_state_t *S, uint64_t inc)
{
    S->t[0] += inc;
    if (S->t[0] < inc) {
        S->t[1]++;
    }
}

static void b2b_init(b2b_state_t *S, size_t outlen)
{
    memset(S, 0, sizeof(*S));
    memcpy(S->h, k_b2b_iv, sizeof(k_b2b_iv));
    S->h[0] ^= 0x01010000ULL ^ (uint64_t)outlen;
    S->outlen = outlen;
}

static void b2b_update(b2b_state_t *S, const uint8_t *in, size_t inlen)
{
    if (!in || inlen == 0U) return;
    while (inlen > 0U) {
        if (S->buflen == B2B_BLOCK_BYTES) {
            b2b_inc_counter(S, B2B_BLOCK_BYTES);
            b2b_compress(S, S->buf);
            S->buflen = 0;
        }
        size_t take = B2B_BLOCK_BYTES - S->buflen;
        if (take > inlen) take = inlen;
        memcpy(S->buf + S->buflen, in, take);
        S->buflen += take;
        in += take;
        inlen -= take;
    }
}

static void b2b_update_u32(b2b_state_t *S, uint32_t v)
{
    uint8_t le[4];
    store_le32(le, v);
    b2b_update(S, le, 4U);
}

static void b2b_final(b2b_state_t *S, uint8_t *out)
{
    b2b_inc_counter(S, (uint64_t)S->buflen);
    S->f[0] = ~0ULL;
    if (S->buflen < B2B_BLOCK_BYTES) {
        memset(S->buf + S->buflen, 0, B2B_BLOCK_BYTES - S->buflen);
    }
    b2b_compress(S, S->buf);

    uint8_t full[B2B_OUT_MAX];
    for (int i = 0; i < 8; i++) {
        store_le64(full + (size_t)i * 8U, S->h[i]);
    }
    memcpy(out, full, S->outlen);
    mbedtls_platform_zeroize(full, sizeof(full));
    mbedtls_platform_zeroize(S, sizeof(*S));
}

/* RFC 9106 §3.3 Variable-Length Hash Function H' (blake2b_long) */
static void blake2b_long(uint8_t *out, size_t outlen, const uint8_t *in, size_t inlen)
{
    b2b_state_t S;
    uint8_t outlen_le[4];
    store_le32(outlen_le, (uint32_t)outlen);

    if (outlen <= B2B_OUT_MAX) {
        b2b_init(&S, outlen);
        b2b_update(&S, outlen_le, 4U);
        b2b_update(&S, in, inlen);
        b2b_final(&S, out);
        return;
    }

    uint8_t buf[B2B_OUT_MAX];
    b2b_init(&S, B2B_OUT_MAX);
    b2b_update(&S, outlen_le, 4U);
    b2b_update(&S, in, inlen);
    b2b_final(&S, buf);

    memcpy(out, buf, 32U);
    out += 32U;
    size_t rem = outlen - 32U;

    while (rem > B2B_OUT_MAX) {
        b2b_init(&S, B2B_OUT_MAX);
        b2b_update(&S, buf, B2B_OUT_MAX);
        b2b_final(&S, buf);
        memcpy(out, buf, 32U);
        out += 32U;
        rem -= 32U;
    }

    b2b_init(&S, rem);
    b2b_update(&S, buf, B2B_OUT_MAX);
    b2b_final(&S, out);
    mbedtls_platform_zeroize(buf, sizeof(buf));
}

/* ============================================================================
 * RFC 9106 Argon2id v1.3 (type = 2, version = 0x13)
 * ============================================================================ */

#define ARGON2_BLOCK_BYTES       1024U
#define ARGON2_QWORDS_IN_BLOCK   128U
#define ARGON2_ADDRESSES_IN_BLK  128U
#define ARGON2_SYNC_POINTS       4U
#define ARGON2_VERSION_13        0x13U
#define ARGON2_TYPE_ID           2U

typedef struct {
    uint64_t v[ARGON2_QWORDS_IN_BLOCK];
} argon2_block_t;

static inline uint64_t fBlaMka(uint64_t x, uint64_t y)
{
    uint64_t m = (uint64_t)(uint32_t)x * (uint64_t)(uint32_t)y;
    return x + y + (m << 1);
}

#define ARGON2_GB(a, b, c, d) do { \
    a = fBlaMka(a, b);             \
    d = rotr64(d ^ a, 32);         \
    c = fBlaMka(c, d);             \
    b = rotr64(b ^ c, 24);         \
    a = fBlaMka(a, b);             \
    d = rotr64(d ^ a, 16);         \
    c = fBlaMka(c, d);             \
    b = rotr64(b ^ c, 63);         \
} while (0)

#define ARGON2_P(v0, v1, v2, v3, v4, v5, v6, v7,          \
                 v8, v9, v10, v11, v12, v13, v14, v15) do { \
    ARGON2_GB(v0, v4, v8,  v12);                          \
    ARGON2_GB(v1, v5, v9,  v13);                          \
    ARGON2_GB(v2, v6, v10, v14);                          \
    ARGON2_GB(v3, v7, v11, v15);                          \
    ARGON2_GB(v0, v5, v10, v15);                          \
    ARGON2_GB(v1, v6, v11, v12);                          \
    ARGON2_GB(v2, v7, v8,  v13);                          \
    ARGON2_GB(v3, v4, v9,  v14);                          \
} while (0)

#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O2")))
#endif
static void argon2_fill_block(const argon2_block_t *prev,
                              const argon2_block_t *ref,
                              argon2_block_t *next,
                              bool with_xor,
                              argon2_block_t *blockR,
                              argon2_block_t *block_tmp)
{
    for (unsigned i = 0; i < ARGON2_QWORDS_IN_BLOCK; i++) {
        uint64_t r = ref->v[i] ^ prev->v[i];
        blockR->v[i] = r;
        block_tmp->v[i] = with_xor ? (r ^ next->v[i]) : r;
    }

    /* Apply P row-wise (8 rows of 16 uint64_t) */
    for (unsigned i = 0; i < 8U; i++) {
        uint64_t *r = &blockR->v[16U * i];
        ARGON2_P(r[0], r[1], r[2],  r[3],  r[4],  r[5],  r[6],  r[7],
                 r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    }

    /* Apply P column-wise (8 columns of 8 pairs of uint64_t) */
    for (unsigned i = 0; i < 8U; i++) {
        unsigned c = 2U * i;
        ARGON2_P(blockR->v[c],       blockR->v[c + 1U],
                 blockR->v[c + 16U], blockR->v[c + 17U],
                 blockR->v[c + 32U], blockR->v[c + 33U],
                 blockR->v[c + 48U], blockR->v[c + 49U],
                 blockR->v[c + 64U], blockR->v[c + 65U],
                 blockR->v[c + 80U], blockR->v[c + 81U],
                 blockR->v[c + 96U], blockR->v[c + 97U],
                 blockR->v[c + 112U], blockR->v[c + 113U]);
    }

    for (unsigned i = 0; i < ARGON2_QWORDS_IN_BLOCK; i++) {
        next->v[i] = blockR->v[i] ^ block_tmp->v[i];
    }
}

static void argon2_next_addresses(argon2_block_t *address_block,
                                  argon2_block_t *input_block,
                                  const argon2_block_t *zero_block,
                                  argon2_block_t *tmp,
                                  argon2_block_t *blockR,
                                  argon2_block_t *block_tmp)
{
    input_block->v[6]++;
    argon2_fill_block(zero_block, input_block, tmp, false, blockR, block_tmp);
    argon2_fill_block(zero_block, tmp, address_block, false, blockR, block_tmp);
}

static void load_block_le(argon2_block_t *dst, const uint8_t raw[ARGON2_BLOCK_BYTES])
{
    for (unsigned i = 0; i < ARGON2_QWORDS_IN_BLOCK; i++) {
        dst->v[i] = load_le64(raw + (size_t)i * 8U);
    }
}

static void store_block_le(uint8_t raw[ARGON2_BLOCK_BYTES], const argon2_block_t *src)
{
    for (unsigned i = 0; i < ARGON2_QWORDS_IN_BLOCK; i++) {
        store_le64(raw + (size_t)i * 8U, src->v[i]);
    }
}

static uint32_t argon2_index_alpha(uint32_t pass, uint32_t slice, uint32_t index,
                                   uint32_t lane_length, uint32_t segment_length,
                                   uint32_t pseudo_rand, bool same_lane)
{
    uint32_t ref_area_size;
    if (pass == 0U) {
        if (slice == 0U) {
            ref_area_size = index - 1U;
        } else if (same_lane) {
            ref_area_size = slice * segment_length + index - 1U;
        } else {
            ref_area_size = slice * segment_length - ((index == 0U) ? 1U : 0U);
        }
    } else {
        if (same_lane) {
            ref_area_size = lane_length - segment_length + index - 1U;
        } else {
            ref_area_size = lane_length - segment_length - ((index == 0U) ? 1U : 0U);
        }
    }

    uint64_t rel_pos = (uint64_t)pseudo_rand;
    rel_pos = (rel_pos * rel_pos) >> 32;
    rel_pos = (uint64_t)ref_area_size - 1ULL - (((uint64_t)ref_area_size * rel_pos) >> 32);

    uint32_t start_pos = 0U;
    if (pass != 0U) {
        start_pos = (slice == ARGON2_SYNC_POINTS - 1U) ? 0U : (slice + 1U) * segment_length;
    }
    return (uint32_t)(((uint64_t)start_pos + rel_pos) % (uint64_t)lane_length);
}

int fido_argon2id_raw_ext(const uint8_t *pwd, size_t pwd_len,
                          const uint8_t *salt, size_t salt_len,
                          const uint8_t *secret, size_t secret_len,
                          const uint8_t *ad, size_t ad_len,
                          uint32_t t_cost, uint32_t m_cost_kib, uint32_t parallelism,
                          uint8_t *out, size_t out_len)
{
    if (!out || out_len < 4U || !salt || salt_len < 8U) return FIDO_ARGON2_ERR_PARAM;
    if (!pwd && pwd_len > 0U) return FIDO_ARGON2_ERR_PARAM;
    if (!secret && secret_len > 0U) return FIDO_ARGON2_ERR_PARAM;
    if (!ad && ad_len > 0U) return FIDO_ARGON2_ERR_PARAM;
    if (t_cost < 1U || parallelism < 1U || parallelism > 255U) return FIDO_ARGON2_ERR_PARAM;
    if (m_cost_kib < 8U * parallelism) return FIDO_ARGON2_ERR_PARAM;

    uint32_t segment_length = m_cost_kib / (ARGON2_SYNC_POINTS * parallelism);
    if (segment_length < 2U) segment_length = 2U;
    uint32_t lane_length = segment_length * ARGON2_SYNC_POINTS;
    uint32_t memory_blocks = lane_length * parallelism;

    /* Single heap allocation for working matrix + 7 scratch blocks (stack usage < 512 B) */
    size_t total_bytes = (size_t)(memory_blocks + 7U) * sizeof(argon2_block_t);
    argon2_block_t *mem = (argon2_block_t *)malloc(total_bytes);
    if (!mem) {
        return FIDO_ARGON2_ERR_MEMORY;
    }

    argon2_block_t *zero_block    = &mem[memory_blocks + 0U];
    argon2_block_t *input_block   = &mem[memory_blocks + 1U];
    argon2_block_t *address_block = &mem[memory_blocks + 2U];
    argon2_block_t *final_blk     = &mem[memory_blocks + 3U];
    argon2_block_t *blockR        = &mem[memory_blocks + 4U];
    argon2_block_t *block_tmp     = &mem[memory_blocks + 5U];
    argon2_block_t *tmp_blk       = &mem[memory_blocks + 6U];
    uint8_t        *raw_blk       = (uint8_t *)tmp_blk;

    /* Step 1: Initial hash H0 (64 bytes) */
    uint8_t h0_buf[72]; /* H0 (64B) || LE32(index) || LE32(lane) */
    b2b_state_t S;
    b2b_init(&S, B2B_OUT_MAX);
    b2b_update_u32(&S, parallelism);
    b2b_update_u32(&S, (uint32_t)out_len);
    b2b_update_u32(&S, m_cost_kib);
    b2b_update_u32(&S, t_cost);
    b2b_update_u32(&S, ARGON2_VERSION_13);
    b2b_update_u32(&S, ARGON2_TYPE_ID);
    b2b_update_u32(&S, (uint32_t)pwd_len);
    b2b_update(&S, pwd, pwd_len);
    b2b_update_u32(&S, (uint32_t)salt_len);
    b2b_update(&S, salt, salt_len);
    b2b_update_u32(&S, (uint32_t)secret_len);
    b2b_update(&S, secret, secret_len);
    b2b_update_u32(&S, (uint32_t)ad_len);
    b2b_update(&S, ad, ad_len);
    b2b_final(&S, h0_buf);

    /* Step 2: Fill first two blocks B[lane][0] and B[lane][1] for every lane */
    for (uint32_t lane = 0; lane < parallelism; lane++) {
        store_le32(h0_buf + 64, 0U);
        store_le32(h0_buf + 68, lane);
        blake2b_long(raw_blk, ARGON2_BLOCK_BYTES, h0_buf, 72U);
        load_block_le(&mem[lane * lane_length + 0U], raw_blk);

        store_le32(h0_buf + 64, 1U);
        store_le32(h0_buf + 68, lane);
        blake2b_long(raw_blk, ARGON2_BLOCK_BYTES, h0_buf, 72U);
        load_block_le(&mem[lane * lane_length + 1U], raw_blk);
    }
    mbedtls_platform_zeroize(h0_buf, sizeof(h0_buf));

    /* Step 3: Main Argon2id memory-filling passes */
    memset(zero_block, 0, sizeof(*zero_block));

    for (uint32_t pass = 0; pass < t_cost; pass++) {
        for (uint32_t slice = 0; slice < ARGON2_SYNC_POINTS; slice++) {
            bool data_indep = (pass == 0U && slice < 2U);
            for (uint32_t lane = 0; lane < parallelism; lane++) {
                uint32_t start_idx = (pass == 0U && slice == 0U) ? 2U : 0U;

                if (data_indep) {
                    memset(input_block, 0, sizeof(*input_block));
                    input_block->v[0] = pass;
                    input_block->v[1] = lane;
                    input_block->v[2] = slice;
                    input_block->v[3] = memory_blocks;
                    input_block->v[4] = t_cost;
                    input_block->v[5] = ARGON2_TYPE_ID;
                    if (pass == 0U && slice == 0U) {
                        argon2_next_addresses(address_block, input_block, zero_block,
                                              tmp_blk, blockR, block_tmp);
                    }
                }

                uint32_t curr_off = lane * lane_length + slice * segment_length + start_idx;
                uint32_t prev_off = (curr_off % lane_length == 0U)
                                    ? (curr_off + lane_length - 1U)
                                    : (curr_off - 1U);

                for (uint32_t idx = start_idx; idx < segment_length; idx++, curr_off++, prev_off++) {
                    if (curr_off % lane_length == 1U) {
                        prev_off = curr_off - 1U;
                    }

                    uint64_t prand;
                    if (data_indep) {
                        if ((idx % ARGON2_ADDRESSES_IN_BLK) == 0U) {
                            argon2_next_addresses(address_block, input_block, zero_block,
                                                  tmp_blk, blockR, block_tmp);
                        }
                        prand = address_block->v[idx % ARGON2_ADDRESSES_IN_BLK];
                    } else {
                        prand = mem[prev_off].v[0];
                    }

                    uint32_t j1 = (uint32_t)(prand & 0xFFFFFFFFULL);
                    uint32_t j2 = (uint32_t)(prand >> 32);
                    uint32_t ref_lane = (pass == 0U && slice == 0U) ? lane : (j2 % parallelism);
                    uint32_t ref_idx = argon2_index_alpha(pass, slice, idx,
                                                          lane_length, segment_length,
                                                          j1, ref_lane == lane);
                    const argon2_block_t *ref_blk  = &mem[ref_lane * lane_length + ref_idx];
                    const argon2_block_t *prev_blk = &mem[prev_off];
                    argon2_block_t *curr_blk       = &mem[curr_off];

                    argon2_fill_block(prev_blk, ref_blk, curr_blk, pass != 0U, blockR, block_tmp);
                }
            }
        }
    }

    /* Step 4: Finalization C = XOR of last block in each lane, tag = H'_{out_len}(C) */
    *final_blk = mem[lane_length - 1U];
    for (uint32_t lane = 1U; lane < parallelism; lane++) {
        const argon2_block_t *last = &mem[lane * lane_length + (lane_length - 1U)];
        for (unsigned i = 0; i < ARGON2_QWORDS_IN_BLOCK; i++) {
            final_blk->v[i] ^= last->v[i];
        }
    }
    store_block_le(raw_blk, final_blk);
    blake2b_long(out, out_len, raw_blk, ARGON2_BLOCK_BYTES);

    /* Unconditionally zeroize all working memory and scratch blocks */
    mbedtls_platform_zeroize(mem, total_bytes);
    free(mem);
    return FIDO_ARGON2_OK;
}

int fido_argon2id_raw(const uint8_t *pwd, size_t pwd_len,
                      const uint8_t *salt, size_t salt_len,
                      uint32_t t_cost, uint32_t m_cost_kib, uint32_t parallelism,
                      uint8_t *out, size_t out_len)
{
    return fido_argon2id_raw_ext(pwd, pwd_len, salt, salt_len,
                                 NULL, 0U, NULL, 0U,
                                 t_cost, m_cost_kib, parallelism,
                                 out, out_len);
}
