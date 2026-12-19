#include <stdlib.h>
#include <string.h>
#include "nand_dhara.h"

static uint8_t ilog2_u32(uint32_t v)
{
    uint8_t r = 0;
    while (v > 1U) {
        v >>= 1;
        r++;
    }
    return r;
}

static inline const nand_dhara_dev_t *to_dev(const struct dhara_nand *n)
{
    return (const nand_dhara_dev_t *)n;
}

static inline uint32_t to_phys_block(const nand_dhara_dev_t *d, dhara_block_t b)
{
    return d->ops.start_block + b;
}

static inline uint32_t to_phys_page(const nand_dhara_dev_t *d, dhara_page_t p)
{
    return (d->ops.start_block * d->ops.pages_per_block) + p;
}

int dhara_nand_is_bad(const struct dhara_nand *n, dhara_block_t b)
{
    const nand_dhara_dev_t *d = to_dev(n);
    if (b >= n->num_blocks || !d->ops.is_bad) {
        return 1;
    }
    return d->ops.is_bad(d->ops.ctx, to_phys_block(d, b));
}

void dhara_nand_mark_bad(const struct dhara_nand *n, dhara_block_t b)
{
    const nand_dhara_dev_t *d = to_dev(n);
    if (b < n->num_blocks && !d->ops.read_only && d->ops.mark_bad) {
        d->ops.mark_bad(d->ops.ctx, to_phys_block(d, b));
    }
}

int dhara_nand_erase(const struct dhara_nand *n, dhara_block_t b, dhara_error_t *err)
{
    const nand_dhara_dev_t *d = to_dev(n);
    if (b >= n->num_blocks || d->ops.read_only || !d->ops.erase) {
        dhara_set_error(err, DHARA_E_BAD_BLOCK);
        return -1;
    }
    if (d->ops.erase(d->ops.ctx, to_phys_block(d, b)) != 0) {
        dhara_set_error(err, DHARA_E_BAD_BLOCK);
        return -1;
    }
    return 0;
}

int dhara_nand_prog(const struct dhara_nand *n, dhara_page_t p,
                    const uint8_t *data, dhara_error_t *err)
{
    const nand_dhara_dev_t *d = to_dev(n);
    if (d->ops.read_only || !d->ops.prog) {
        dhara_set_error(err, DHARA_E_BAD_BLOCK);
        return -1;
    }
    if (d->ops.prog(d->ops.ctx, to_phys_page(d, p), data) != 0) {
        dhara_set_error(err, DHARA_E_BAD_BLOCK);
        return -1;
    }
    return 0;
}

int dhara_nand_is_free(const struct dhara_nand *n, dhara_page_t p)
{
    const nand_dhara_dev_t *d = to_dev(n);
    uint8_t buf[2048];
    size_t psize = d->ops.page_size;
    size_t off = 0;

    if (!d->ops.read) {
        return 0;
    }
    while (off < psize) {
        size_t chunk = (psize - off > sizeof(buf)) ? sizeof(buf) : (psize - off);
        if (d->ops.read(d->ops.ctx, to_phys_page(d, p), off, chunk, buf) != 0) {
            return 0;
        }
        for (size_t i = 0; i < chunk; i++) {
            if (buf[i] != 0xFFU) {
                return 0;
            }
        }
        off += chunk;
    }
    return 1;
}

int dhara_nand_read(const struct dhara_nand *n, dhara_page_t p,
                    size_t offset, size_t length,
                    uint8_t *data, dhara_error_t *err)
{
    const nand_dhara_dev_t *d = to_dev(n);
    if (!d->ops.read) {
        dhara_set_error(err, DHARA_E_ECC);
        return -1;
    }
    if (d->ops.read(d->ops.ctx, to_phys_page(d, p), offset, length, data) != 0) {
        dhara_set_error(err, DHARA_E_ECC);
        return -1;
    }
    return 0;
}

int dhara_nand_copy(const struct dhara_nand *n,
                    dhara_page_t src, dhara_page_t dst,
                    dhara_error_t *err)
{
    const nand_dhara_dev_t *d = to_dev(n);
    uint8_t tmp[2048];

    if (d->ops.page_size > sizeof(tmp) || !d->ops.read || !d->ops.prog || d->ops.read_only) {
        dhara_set_error(err, DHARA_E_BAD_BLOCK);
        return -1;
    }
    if (d->ops.read(d->ops.ctx, to_phys_page(d, src), 0, d->ops.page_size, tmp) != 0) {
        dhara_set_error(err, DHARA_E_ECC);
        return -1;
    }
    if (d->ops.prog(d->ops.ctx, to_phys_page(d, dst), tmp) != 0) {
        dhara_set_error(err, DHARA_E_BAD_BLOCK);
        return -1;
    }
    return 0;
}

int nand_dhara_init(nand_dhara_dev_t *dev, const nand_raw_ops_t *ops, uint8_t gc_ratio)
{
    dhara_error_t err = DHARA_E_NONE;

    if (!dev || !ops || ops->page_size == 0U || ops->pages_per_block == 0U || ops->num_blocks == 0U) {
        return -1;
    }
    memset(dev, 0, sizeof(*dev));
    dev->ops = *ops;
    dev->page_buf = (uint8_t *)malloc(ops->page_size);
    if (!dev->page_buf) {
        return -2;
    }

    dev->nand.log2_page_size = ilog2_u32(ops->page_size);
    dev->nand.log2_ppb = ilog2_u32(ops->pages_per_block);
    dev->nand.num_blocks = ops->num_blocks;

    dhara_map_init(&dev->map, &dev->nand, dev->page_buf, gc_ratio ? gc_ratio : 4U);
    dev->resumed = (dhara_map_resume(&dev->map, &err) == 0);
    dev->initialized = true;
    return 0;
}

void nand_dhara_deinit(nand_dhara_dev_t *dev)
{
    if (!dev) {
        return;
    }
    free(dev->page_buf);
    dev->page_buf = NULL;
    dev->initialized = false;
    dev->resumed = false;
}

int nand_dhara_read_sector(nand_dhara_dev_t *dev, uint32_t sector, uint8_t *buf, dhara_error_t *err)
{
    if (!dev || !dev->initialized) {
        return -1;
    }
    return dhara_map_read(&dev->map, sector, buf, err);
}

int nand_dhara_write_sector(nand_dhara_dev_t *dev, uint32_t sector, const uint8_t *buf, dhara_error_t *err)
{
    if (!dev || !dev->initialized || dev->ops.read_only) {
        return -1;
    }
    return dhara_map_write(&dev->map, sector, buf, err);
}

int nand_dhara_trim_sector(nand_dhara_dev_t *dev, uint32_t sector, dhara_error_t *err)
{
    if (!dev || !dev->initialized || dev->ops.read_only) {
        return -1;
    }
    return dhara_map_trim(&dev->map, sector, err);
}

int nand_dhara_sync(nand_dhara_dev_t *dev, dhara_error_t *err)
{
    if (!dev || !dev->initialized) {
        return -1;
    }
    if (dev->ops.read_only) {
        return 0;
    }
    return dhara_map_sync(&dev->map, err);
}

uint32_t nand_dhara_capacity_sectors(const nand_dhara_dev_t *dev)
{
    if (!dev || !dev->initialized) {
        return 0U;
    }
    return (uint32_t)dhara_map_capacity(&dev->map);
}
