/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef F1BASE_H
#define F1BASE_H

#include <stdbool.h>
#include <stdint.h>

#define F1BASE_ABI 1

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t next;
    uint32_t period;
    uint32_t den;
    uint32_t rem;
    uint32_t carry;
} f1_pacer;

typedef struct {
    uint64_t start;
    uint32_t bytes;
} f1_window;

/* Timescale remainder and denominator describe exact constant-rate sample pacing. */
void     f1_init(f1_pacer *p, uint32_t period, uint32_t rem, uint32_t den);
uint32_t f1_wait(f1_pacer *p, uint64_t now);
uint32_t f1_window_hit(const f1_window *w, uint64_t offset, uint32_t size);
uint32_t f1_slot_delay(unsigned attempt);
uint32_t f1_queue_depth(uint32_t total_kib);

#ifdef __cplusplus
}
#endif

#endif /* F1BASE_H */
