#include "soft_clock.h"

#include <stdio.h>

#ifndef EPASS_HOST_TEST
#include "bsp_timer.h"
#endif

static bool     s_clock_set = false;
static uint64_t s_base_epoch = 0ULL;
static uint64_t s_base_us = 0ULL;
static int8_t   s_tz_hours = 8;

void soft_clock_init(int8_t tz_offset_hours)
{
    if (tz_offset_hours < -12 || tz_offset_hours > 14) {
        tz_offset_hours = 8;
    }
    s_tz_hours = tz_offset_hours;
    s_clock_set = false;
    s_base_epoch = 0ULL;
    s_base_us = 0ULL;
}

void soft_clock_set_epoch(uint64_t unix_epoch_sec, int8_t tz_offset_hours, uint64_t now_us)
{
    if (tz_offset_hours < -12 || tz_offset_hours > 14) {
        tz_offset_hours = s_tz_hours;
    }
    s_base_epoch = unix_epoch_sec;
    s_base_us = now_us;
    s_tz_hours = tz_offset_hours;
    s_clock_set = (unix_epoch_sec > 0ULL);
}

bool soft_clock_is_set(void)
{
    return s_clock_set;
}

int8_t soft_clock_get_tz(void)
{
    return s_tz_hours;
}

uint64_t soft_clock_get_epoch_at(uint64_t now_us)
{
    if (!s_clock_set) {
        return 0ULL;
    }
    uint64_t delta_sec = (now_us >= s_base_us) ? ((now_us - s_base_us) / 1000000ULL) : 0ULL;
    return s_base_epoch + delta_sec;
}

/* Civil calendar conversion (Howard Hinnant algorithm, zero libc tzdata dependency) */
static void epoch_to_ymd_hms(int64_t local_sec,
                             int *year, int *month, int *day,
                             int *hour, int *min, int *sec)
{
    int64_t days = local_sec / 86400LL;
    int64_t rem = local_sec % 86400LL;
    if (rem < 0) {
        rem += 86400LL;
        days -= 1LL;
    }
    *hour = (int)(rem / 3600LL);
    *min  = (int)((rem % 3600LL) / 60LL);
    *sec  = (int)(rem % 60LL);

    int64_t z = days + 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    uint32_t doe = (uint32_t)(z - era * 146097LL);
    uint32_t yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    int64_t y = (int64_t)yoe + era * 400LL;
    uint32_t doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    uint32_t mp = (5U * doy + 2U) / 153U;
    uint32_t d = doy - (153U * mp + 2U) / 5U + 1U;
    uint32_t m = mp + (mp < 10U ? 3U : (uint32_t)(-9));
    y += (m <= 2U) ? 1 : 0;

    *year = (int)y;
    *month = (int)m;
    *day = (int)d;
}

void soft_clock_format_hm_at(uint64_t now_us, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return;
    if (!s_clock_set) {
        snprintf(out, out_sz, "--:--");
        return;
    }
    int64_t local = (int64_t)soft_clock_get_epoch_at(now_us) + (int64_t)s_tz_hours * 3600LL;
    int y, mo, d, h, mi, s;
    epoch_to_ymd_hms(local, &y, &mo, &d, &h, &mi, &s);
    snprintf(out, out_sz, "%02d:%02d", h, mi);
}

void soft_clock_format_iso_at(uint64_t now_us, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return;
    if (!s_clock_set) {
        snprintf(out, out_sz, "unset");
        return;
    }
    int64_t local = (int64_t)soft_clock_get_epoch_at(now_us) + (int64_t)s_tz_hours * 3600LL;
    int y, mo, d, h, mi, s;
    epoch_to_ymd_hms(local, &y, &mo, &d, &h, &mi, &s);
    snprintf(out, out_sz, "%04d-%02d-%02d %02d:%02d:%02d UTC%+d",
             y, mo, d, h, mi, s, (int)s_tz_hours);
}

#ifndef EPASS_HOST_TEST
void soft_clock_set(uint64_t unix_epoch_sec, int8_t tz_offset_hours)
{
    soft_clock_set_epoch(unix_epoch_sec, tz_offset_hours, bsp_timer_get_us64());
}

uint64_t soft_clock_now_epoch(void)
{
    return soft_clock_get_epoch_at(bsp_timer_get_us64());
}

void soft_clock_format_hm(char *out, size_t out_sz)
{
    soft_clock_format_hm_at(bsp_timer_get_us64(), out, out_sz);
}

void soft_clock_format_iso(char *out, size_t out_sz)
{
    soft_clock_format_iso_at(bsp_timer_get_us64(), out, out_sz);
}
#endif
