#include "bsp_dma_pool.h"
#include "arm926_mem.h"
#include "FreeRTOS.h"
#include "task.h"

extern uint8_t __dma_pool_start__[];
extern uint8_t __dma_pool_end__[];

static inline uintptr_t dma_pool_start_addr(void)
{
    return g_arm926_dma_start ? g_arm926_dma_start : (uintptr_t)__dma_pool_start__;
}

static inline uintptr_t dma_pool_end_addr(void)
{
    return g_arm926_dma_end ? g_arm926_dma_end : (uintptr_t)__dma_pool_end__;
}

/*
 * First-fit coalescing block allocator inside the 16 MiB non-cacheable DMA pool.
 * Every user pointer is guaranteed >= 64-byte aligned and stores a 64-byte metadata
 * header immediately before the returned payload.
 */
#define DMA_BLOCK_MAGIC 0x444D4142UL

typedef struct dma_block {
    uint32_t magic;
    uint32_t used;
    size_t   total_size; /* includes this 64-byte header + user payload */
    struct dma_block *next;
    uint8_t  pad[64U - sizeof(uint32_t) * 2U - sizeof(size_t) - sizeof(void *)];
} dma_block_t;

_Static_assert(sizeof(dma_block_t) == 64U, "dma_block_t must be 64 bytes");

static dma_block_t *s_head = NULL;
static size_t s_used_bytes = 0;

static void dma_pool_lock(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        vTaskSuspendAll();
    }
}

static void dma_pool_unlock(void)
{
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        (void)xTaskResumeAll();
    }
}

static void dma_pool_init_locked(void)
{
    if (s_head != NULL) {
        return;
    }
    uintptr_t base = (dma_pool_start_addr() + 63U) & ~(uintptr_t)63U;
    uintptr_t end  = dma_pool_end_addr() & ~(uintptr_t)63U;
    if (end <= base + sizeof(dma_block_t)) {
        return;
    }
    s_head = (dma_block_t *)base;
    s_head->magic = DMA_BLOCK_MAGIC;
    s_head->used = 0U;
    s_head->total_size = (size_t)(end - base);
    s_head->next = NULL;
    s_used_bytes = 0U;
}

void *bsp_dma_pool_alloc(size_t size, size_t align)
{
    if (size == 0U) {
        return NULL;
    }
    if (align < 64U) {
        align = 64U;
    }
    if ((align & (align - 1U)) != 0U) {
        return NULL;
    }

    size_t req_payload = (size + 63U) & ~(size_t)63U;
    void *ret = NULL;

    dma_pool_lock();
    dma_pool_init_locked();

    dma_block_t *cur = s_head;
    while (cur != NULL) {
        if (!cur->used) {
            uintptr_t blk_addr = (uintptr_t)cur;
            uintptr_t min_pay  = blk_addr + sizeof(dma_block_t);
            uintptr_t aligned_pay = (min_pay + (align - 1U)) & ~(uintptr_t)(align - 1U);
            size_t front_gap = (size_t)(aligned_pay - min_pay);
            if (front_gap > 0U && front_gap < sizeof(dma_block_t) + 64U) {
                aligned_pay += align;
                front_gap += align;
            }
            size_t need = sizeof(dma_block_t) + front_gap + req_payload;

            if (cur->total_size >= need) {
                if (front_gap >= sizeof(dma_block_t) + 64U) {
                    /* Split leading alignment gap into its own free block */
                    dma_block_t *aligned_blk = (dma_block_t *)(aligned_pay - sizeof(dma_block_t));
                    aligned_blk->magic = DMA_BLOCK_MAGIC;
                    aligned_blk->used = 0U;
                    aligned_blk->total_size = cur->total_size - front_gap;
                    aligned_blk->next = cur->next;

                    cur->total_size = front_gap;
                    cur->next = aligned_blk;
                    cur = aligned_blk;
                    need = sizeof(dma_block_t) + req_payload;
                }

                /* Split trailing remainder if large enough */
                if (cur->total_size >= need + sizeof(dma_block_t) + 64U) {
                    dma_block_t *rem = (dma_block_t *)((uintptr_t)cur + need);
                    rem->magic = DMA_BLOCK_MAGIC;
                    rem->used = 0U;
                    rem->total_size = cur->total_size - need;
                    rem->next = cur->next;

                    cur->total_size = need;
                    cur->next = rem;
                }

                cur->used = 1U;
                s_used_bytes += cur->total_size;
                ret = (void *)((uintptr_t)cur + sizeof(dma_block_t));
                break;
            }
        }
        cur = cur->next;
    }

    dma_pool_unlock();
    return ret;
}

void bsp_dma_pool_free(void *ptr)
{
    if (!ptr) {
        return;
    }
    uintptr_t uptr = (uintptr_t)ptr;
    uintptr_t pool_start = dma_pool_start_addr();
    uintptr_t pool_end   = dma_pool_end_addr();
    if (uptr < pool_start + sizeof(dma_block_t) || uptr >= pool_end) {
        return;
    }

    dma_block_t *hdr = (dma_block_t *)(uptr - sizeof(dma_block_t));
    dma_pool_lock();
    if (hdr->magic == DMA_BLOCK_MAGIC && hdr->used) {
        hdr->used = 0U;
        if (s_used_bytes >= hdr->total_size) {
            s_used_bytes -= hdr->total_size;
        } else {
            s_used_bytes = 0U;
        }
        /* Coalesce all adjacent free blocks from head */
        dma_block_t *cur = s_head;
        while (cur != NULL && cur->next != NULL) {
            if (!cur->used && !cur->next->used &&
                ((uintptr_t)cur + cur->total_size == (uintptr_t)cur->next)) {
                cur->total_size += cur->next->total_size;
                cur->next = cur->next->next;
            } else {
                cur = cur->next;
            }
        }
    }
    dma_pool_unlock();
}

size_t bsp_dma_pool_used(void)
{
    return s_used_bytes;
}

size_t bsp_dma_pool_total(void)
{
    uintptr_t s = dma_pool_start_addr();
    uintptr_t e = dma_pool_end_addr();
    return (e > s) ? (size_t)(e - s) : 0U;
}

uintptr_t bsp_dma_pool_base(void)
{
    return dma_pool_start_addr();
}
