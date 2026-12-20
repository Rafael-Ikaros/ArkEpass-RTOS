#pragma once

#include <stddef.h>
#include <stdint.h>

void *bsp_dma_pool_alloc(size_t size, size_t align);
void  bsp_dma_pool_free(void *ptr);
size_t bsp_dma_pool_used(void);
size_t bsp_dma_pool_total(void);
uintptr_t bsp_dma_pool_base(void);
