#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/drm_warpper.h"

#define C8PAL_CACHE_VERSION 1

static inline void c8pal_init(drm_warpper_t *dw) { (void)dw; }
static inline void c8pal_restore_baked(void) {}
static inline uint32_t c8pal_color(uint8_t idx) { (void)idx; return 0U; }
static inline uint8_t c8pal_index(uint32_t argb) { (void)argb; return 0U; }
static inline void c8pal_reset_opaque_cache(void) {}
static inline int c8pal_find_exact(uint32_t argb) { (void)argb; return -1; }
static inline void c8pal_write_range(int base, const uint32_t *colors, int n) { (void)base; (void)colors; (void)n; }
static inline bool c8pal_commit(void) { return true; }
static inline int c8pal_load_or_quantize(const char *p, uint32_t *px, int w, int h, int max_n, uint32_t *out)
{ (void)p; (void)px; (void)w; (void)h; (void)max_n; (void)out; return 0; }
static inline void c8pal_pool_add(uint32_t *pool, int *n, int cap, const uint32_t *colors, int cnt)
{ (void)pool; (void)n; (void)cap; (void)colors; (void)cnt; }
static inline void c8pal_pool_add_ramp(uint32_t *pool, int *n, int cap, uint32_t color, int levels)
{ (void)pool; (void)n; (void)cap; (void)color; (void)levels; }
