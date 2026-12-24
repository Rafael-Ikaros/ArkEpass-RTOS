/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "f1base.h"

void f1_init(f1_pacer *p, uint32_t period, uint32_t rem, uint32_t den)
{
    p->next   = 0ULL;
    p->period = period ? period : 33333U;
    p->carry  = 0U;
    p->den    = den ? den : 1U;
    p->rem    = (rem < p->den) ? rem : 0U;
}

/* Rebase after a stall rather than flushing a burst of overdue frames. */
uint32_t f1_wait(f1_pacer *p, uint64_t now)
{
    if (!p->next ||
        (now > p->next && (now - p->next) >= (uint64_t)p->period) ||
        (p->next > now && (p->next - now) > (uint64_t)p->period + 1ULL)) {
        p->next  = now;
        p->carry = 0U;
    }
    uint32_t wait = (p->next > now) ? (uint32_t)(p->next - now) : 0U;
    p->next += p->period;
    if (p->carry >= p->den - p->rem) {
        p->carry -= p->den - p->rem;
        p->next++;
    } else {
        p->carry += p->rem;
    }
    return wait;
}

uint32_t f1_window_hit(const f1_window *w, uint64_t offset, uint32_t size)
{
    if (!size || offset < w->start || size > w->bytes ||
        (offset - w->start) > (uint64_t)(w->bytes - size)) {
        return UINT32_MAX;
    }
    return (uint32_t)(offset - w->start);
}

uint32_t f1_slot_delay(unsigned attempt)
{
    /* Fast retry right after vblank, then exponential backoff capped at 5ms. */
    return (attempt < 3U) ? (1000U << attempt) : 5000U;
}

uint32_t f1_queue_depth(uint32_t total_kib)
{
    return (total_kib >= 40960U) ? 3U : 0U;
}
