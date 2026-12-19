#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Soft wall-clock driven by monotonic microsecond counter (no RTC crystal on F1C200s).
 * Returns "--:--" until synced via CLI (`time set <epoch> [tz]`) or HTTP (`POST /api/time`). */

void soft_clock_init(int8_t tz_offset_hours);
void soft_clock_set_epoch(uint64_t unix_epoch_sec, int8_t tz_offset_hours, uint64_t now_us);
bool soft_clock_is_set(void);
uint64_t soft_clock_get_epoch_at(uint64_t now_us);
int8_t soft_clock_get_tz(void);

/* Pure formatters (host-testable) */
void soft_clock_format_hm_at(uint64_t now_us, char *out, size_t out_sz);
void soft_clock_format_iso_at(uint64_t now_us, char *out, size_t out_sz);

#ifndef EPASS_HOST_TEST
void soft_clock_set(uint64_t unix_epoch_sec, int8_t tz_offset_hours);
uint64_t soft_clock_now_epoch(void);
void soft_clock_format_hm(char *out, size_t out_sz);
void soft_clock_format_iso(char *out, size_t out_sz);
#endif
