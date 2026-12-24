/*
 * Emulation-prevention-aware bitstream reader (32-bit hot path + ARMv5TE CLZ).
 * Semantics mirror GStreamer's NalReader (LGPL). See bitreader.h.
 */

#include "bitreader.h"

void br_init(struct bitreader *br, const uint8_t *data, unsigned int size)
{
	br->data = data;
	br->size = size;
	br->n_epb = 0;
	br->byte = 0;
	br->bits_in_cache = 0;
	br->first_byte = 0;
	br->epb_cache = 0xffffffU;
	br->cache = 0;
}

static inline bool br_refill(struct bitreader *br)
{
	while (br->byte < br->size) {
		unsigned int v = br->data[br->byte++];
		br->epb_cache = ((br->epb_cache << 8) | v) & 0xffffffU;
		/* emulation_prevention_three_byte: 0x000003 */
		if (br->epb_cache == 0x3U) {
			br->n_epb++;
			continue;
		}
		br->first_byte = (uint8_t)v;
		br->bits_in_cache = 8;
		return true;
	}
	return false;
}

static inline uint32_t br_mask(unsigned int n)
{
	if (n == 0)
		return 0U;
	if (n >= 32U)
		return 0xffffffffU;
	return (1U << n) - 1U;
}

static inline uint32_t br_take(struct bitreader *br, unsigned int n)
{
	br->bits_in_cache -= n;
	return ((uint32_t)br->first_byte >> br->bits_in_cache) & br_mask(n);
}

bool br_read(struct bitreader *br, uint32_t *val, unsigned int nbits)
{
	if (nbits == 0) {
		*val = 0;
		return true;
	}
	if (nbits > 32U)
		return false;

	if (nbits <= br->bits_in_cache) {
		*val = br_take(br, nbits);
		return true;
	}

	if ((nbits - br->bits_in_cache + 7U) / 8U > br->size - br->byte)
		return false;

	nbits -= br->bits_in_cache;
	uint32_t v = br_take(br, br->bits_in_cache);
	while (nbits > 0) {
		if (!br_refill(br)) {
			br->byte = br->size;
			br->bits_in_cache = 0;
			return false;
		}
		unsigned int k = (nbits > 8U) ? 8U : nbits;
		v = (v << k) | br_take(br, k);
		nbits -= k;
	}
	*val = v;
	return true;
}

uint32_t br_u(struct bitreader *br, unsigned int nbits)
{
	if (nbits == 0)
		return 0;
	if (nbits <= br->bits_in_cache)
		return br_take(br, nbits);
	uint32_t v = 0;
	br_read(br, &v, nbits);
	return v;
}

uint32_t br_u1(struct bitreader *br)
{
	if (!br->bits_in_cache && !br_refill(br)) {
		br->byte = br->size;
		br->bits_in_cache = 0;
		return 0;
	}
	return ((uint32_t)br->first_byte >> --br->bits_in_cache) & 1U;
}

bool br_skip(struct bitreader *br, unsigned int nbits)
{
	uint32_t dummy;

	while (nbits > 32U) {
		if (!br_read(br, &dummy, 32U))
			return false;
		nbits -= 32U;
	}
	return br_read(br, &dummy, nbits);
}

bool br_ue(struct bitreader *br, uint32_t *val)
{
	unsigned int zeros = 0;

	for (;;) {
		if (!br->bits_in_cache && !br_refill(br)) {
			br->byte = br->size;
			br->bits_in_cache = 0;
			return false;
		}
		unsigned int n = br->bits_in_cache;
		uint32_t v = (uint32_t)br->first_byte & br_mask(n);
		if (!v) {
			zeros += n;
			br->bits_in_cache = 0;
			if (zeros > 31U)
				return false;
			continue;
		}
		/* CLZ is a single ARMv5TE instruction; skip leading zeros in one step. */
		unsigned int z = (unsigned int)__builtin_clz(v) - (32U - n);
		br->bits_in_cache = n - z - 1U;
		zeros += z;
		if (zeros > 31U)
			return false;
		uint32_t suffix = 0;
		if (zeros <= br->bits_in_cache) {
			suffix = br_take(br, zeros);
		} else if (!br_read(br, &suffix, zeros)) {
			return false;
		}
		*val = br_mask(zeros) + suffix;
		return true;
	}
}

bool br_se(struct bitreader *br, int32_t *val)
{
	uint32_t value;

	if (!br_ue(br, &value))
		return false;

	if (value & 1U)
		*val = (int32_t)((value / 2U) + 1U);
	else
		*val = -(int32_t)(value / 2U);
	return true;
}

uint32_t br_ue_v(struct bitreader *br)
{
	uint32_t v = 0;
	br_ue(br, &v);
	return v;
}

int32_t br_se_v(struct bitreader *br)
{
	int32_t v = 0;
	br_se(br, &v);
	return v;
}

unsigned int br_pos(const struct bitreader *br)
{
	return br->byte * 8U - br->bits_in_cache;
}

unsigned int br_remaining(const struct bitreader *br)
{
	return (br->size - br->byte) * 8U + br->bits_in_cache;
}

unsigned int br_epb_count(const struct bitreader *br)
{
	return br->n_epb;
}

bool br_byte_aligned(const struct bitreader *br)
{
	return br->bits_in_cache == 0;
}

bool br_more_rbsp_data(const struct bitreader *br)
{
	struct bitreader tmp = *br;
	uint32_t stop_bit = 0;

	if (!br_remaining(&tmp))
		return false;
	if (!br_read(&tmp, &stop_bit, 1))
		return false;
	if (!stop_bit)
		return true;
	if ((uint32_t)tmp.first_byte & br_mask(tmp.bits_in_cache))
		return true;
	tmp.bits_in_cache = 0;
	while (br_refill(&tmp)) {
		if (tmp.first_byte)
			return true;
	}
	return false;
}
