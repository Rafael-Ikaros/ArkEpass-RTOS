#include <stdlib.h>
#include <string.h>
#include "bsp_lradc.h"
#ifndef EPASS_HOST_TEST
#include "bsp_timer.h"
#include "syscfg.h"
#include "suniv_regs.h"
#endif

/* Pure OCV calculation (host-testable, matches upstream epass.dtsi) */
void bsp_battery_calc_from_raw(int raw, bsp_battery_info_t *out)
{
    static const struct {
        uint32_t mv;
        int      pct;
    } ocv_table[] = {
        { 4200U, 100 },
        { 4050U,  75 },
        { 3900U,  50 },
        { 3750U,  25 },
        { 3600U,   0 },
    };

    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->raw = raw;
    if (raw < 0) {
        return;
    }
    if (raw > 4095) {
        raw = 4095;
    }

    /* V_adc = raw * 3000 / 4095 mV; V_bat = V_adc * 2294 / 1000 */
    uint32_t mv = (uint32_t)(((uint64_t)(uint32_t)raw * 3000ULL * 2294ULL + 2047500ULL) / 4095000ULL);
    out->voltage_mv = mv;
    bool saturated = (raw >= BSP_BAT_SATURATED_RAW) || (mv > BSP_BAT_PRESENT_MAX_MV);
    out->present = !saturated && (mv >= BSP_BAT_PRESENT_MIN_MV);
    out->charging = out->present && (mv >= BSP_BAT_CHARGING_THRESH_MV);
    out->capacity_reliable = out->present && !out->charging;

    if (!out->present) {
        out->percent = 0;
        return;
    }
    if (mv >= ocv_table[0].mv) {
        out->percent = 100;
        return;
    }
    const size_t n = sizeof(ocv_table) / sizeof(ocv_table[0]);
    if (mv <= ocv_table[n - 1U].mv) {
        out->percent = 0;
        return;
    }
    for (size_t i = 0; i + 1U < n; i++) {
        if (mv <= ocv_table[i].mv && mv >= ocv_table[i + 1U].mv) {
            uint32_t span_mv = ocv_table[i].mv - ocv_table[i + 1U].mv;
            uint32_t delta_mv = mv - ocv_table[i + 1U].mv;
            int span_pct = ocv_table[i].pct - ocv_table[i + 1U].pct;
            out->percent = ocv_table[i + 1U].pct +
                (int)((delta_mv * (uint32_t)span_pct + span_mv / 2U) / span_mv);
            return;
        }
    }
}

#ifndef EPASS_HOST_TEST

/* LRADC registers */
#define LRADC_CTRL          (SUNIV_LRADC_BASE + 0x00)
#define LRADC_INTC          (SUNIV_LRADC_BASE + 0x04)
#define LRADC_INTS          (SUNIV_LRADC_BASE + 0x08)
#define LRADC_DATA0         (SUNIV_LRADC_BASE + 0x0C)

/* GPADC (RTP/Touchscreen controller used for battery sense on PA0) */
#define PIO_PA_CFG0         (SUNIV_PIO_BASE + 0x00)
#define GPADC_CTRL0         (SUNIV_GPADC_BASE + 0x00)
#define GPADC_CTRL1         (SUNIV_GPADC_BASE + 0x04)
#define GPADC_CTRL3         (SUNIV_GPADC_BASE + 0x0C)
#define GPADC_INT_FIFOC     (SUNIV_GPADC_BASE + 0x10)
#define GPADC_INT_FIFOS     (SUNIV_GPADC_BASE + 0x14)
#define GPADC_DATA          (SUNIV_GPADC_BASE + 0x24)

static int s_bat_hist[8];
static uint32_t s_bat_hist_count = 0;
static uint32_t s_bat_hist_idx = 0;

void bsp_lradc_init(void)
{
    static bool s_inited = false;
    if (s_inited) {
        return;
    }
    /* Enable LRADC ch0 at 250 Hz, HOLD_EN, 1 sample debounce, VREF=3.0V * 2/3 = 2.0V */
    REG32(LRADC_INTC) = 0;
    REG32(LRADC_INTS) = 0xFFFFFFFFUL;
    REG32(LRADC_CTRL) = (2UL << 24) | (1UL << 8) | BIT(6) | BIT(0);
    /* Wait for initial conversion stabilization (~20 ms) so DATA0 doesn't read mid-scale reset value */
    bsp_udelay(20000);
    REG32(LRADC_INTS) = 0xFFFFFFFFUL;
    s_inited = true;
}

uint32_t bsp_lradc_read_raw(void)
{
    return REG32(LRADC_DATA0) & 0x3FU;
}

uint32_t bsp_lradc_read_mv(void)
{
    uint32_t raw = bsp_lradc_read_raw();
    /* Suniv LRADC internal VREF = 3.0V * 2 / 3 = 2000 mV full scale (63) */
    return (raw * 2000UL) / 63UL;
}

static epass_key_t match_table(uint32_t mv, const uint32_t *volt_mv, const epass_key_t *keys, int count)
{
    if (mv > 1750U) {
        return EPASS_KEY_NONE; /* No button pressed (~2.0V pull-up) */
    }
    int best = -1;
    uint32_t best_diff = 220U; /* +-220 mV tolerance */
    for (int i = 0; i < count; i++) {
        uint32_t diff = (mv > volt_mv[i]) ? (mv - volt_mv[i]) : (volt_mv[i] - mv);
        if (diff < best_diff) {
            best_diff = diff;
            best = i;
        }
    }
    return (best >= 0) ? keys[best] : EPASS_KEY_NONE;
}

epass_key_t bsp_lradc_poll_key(uint32_t board_rev)
{
    uint32_t mv = bsp_lradc_read_mv();

    if (board_rev == EPASS_BOARD_REV_0_2) {
        static const uint32_t v02[] = { 0, 444, 825, 1111, 1365, 1556 };
        static const epass_key_t k02[] = {
            EPASS_KEY_1, EPASS_KEY_2, EPASS_KEY_3, EPASS_KEY_4, EPASS_KEY_5, EPASS_KEY_6
        };
        return match_table(mv, v02, k02, 6);
    }
    if (board_rev == EPASS_BOARD_REV_B0_1) {
        return EPASS_KEY_NONE; /* ArkEPass B0.1 has no physical LRADC key ladder */
    }
    if (board_rev == EPASS_BOARD_REV_0_6) {
        static const uint32_t v06[] = { 0, 444, 825, 1111, 1397 };
        static const epass_key_t k06[] = {
            EPASS_KEY_0, EPASS_KEY_4, EPASS_KEY_3, EPASS_KEY_2, EPASS_KEY_1
        };
        return match_table(mv, v06, k06, 5);
    }
    /* v0.3 / v0.5 */
    static const uint32_t v05[] = { 0, 444, 825, 1111 };
    static const epass_key_t k05[] = {
        EPASS_KEY_4, EPASS_KEY_3, EPASS_KEY_2, EPASS_KEY_1
    };
    return match_table(mv, v05, k05, 4);
}

void bsp_gpadc_init_for_board(uint32_t board_rev)
{
    uint32_t val;
    uint32_t chan = (board_rev == EPASS_BOARD_REV_B0_1) ? 1U : 0U;

    /* PA0 (v0.2~v0.6) or PA1 (B0.1) -> function 2 (rtp / aux ADC input).
     * Never touch PA2 (SSD2828 RESET on B0.1)! */
    REG32(SUNIV_CCU_BASE + 0x068) |= BIT(19);
    val = REG32(PIO_PA_CFG0);
    if (chan == 1U) {
        val &= ~(0x7UL << 4);
        val |= (0x2UL << 4);
    } else {
        val &= ~0x7UL;
        val |= 0x2UL;
    }
    REG32(PIO_PA_CFG0) = val;

    /* Matches 0007-suniv-battery-adc + 0020-sun4i-gpadc-f1c-stability:
     * TP_CTRL1[3:0] are per-channel enable bits -> BIT(chan) */
    REG32(GPADC_CTRL0) = (2UL << 20) | (5UL << 16) | 1023UL;
    REG32(GPADC_CTRL1) = BIT(5) | BIT(4) | BIT(chan);
    REG32(GPADC_CTRL3) = BIT(2) | 3UL; /* FILTER_EN | FILTER_TYPE(3) */
    bsp_udelay(5000);
    REG32(GPADC_INT_FIFOC) = (1UL << 8) | BIT(4); /* Flush FIFO after channel settles */
    REG32(GPADC_INT_FIFOS) = 0xFFFFFFFFUL;
    s_bat_hist_count = 0;
    s_bat_hist_idx = 0;
}

void bsp_gpadc_init(void)
{
    bsp_gpadc_init_for_board(EPASS_BOARD_REV_0_6);
}

int bsp_gpadc_read_battery_raw(void)
{
    /* Wait briefly if FIFO currently empty, otherwise return latest sample */
    if (REG32(GPADC_INT_FIFOS) & BIT(16)) {
        int v = (int)(REG32(GPADC_DATA) & 0xFFFU);
        REG32(GPADC_INT_FIFOS) = BIT(16);
        return v;
    }
    uint64_t deadline = bsp_timer_get_us64() + 25000ULL;
    while (!(REG32(GPADC_INT_FIFOS) & BIT(16))) {
        if (bsp_timer_get_us64() > deadline) {
            return -1;
        }
    }
    int v = (int)(REG32(GPADC_DATA) & 0xFFFU);
    REG32(GPADC_INT_FIFOS) = BIT(16);
    return v;
}

bool bsp_battery_read(bsp_battery_info_t *out)
{
    int raw = bsp_gpadc_read_battery_raw();
    if (raw < 0) {
        if (s_bat_hist_count == 0U) {
            bsp_battery_calc_from_raw(-1, out);
            return false;
        }
    } else {
        s_bat_hist[s_bat_hist_idx] = raw;
        s_bat_hist_idx = (s_bat_hist_idx + 1U) & 7U;
        if (s_bat_hist_count < 8U) {
            s_bat_hist_count++;
        }
    }

    int32_t sum = 0;
    for (uint32_t i = 0; i < s_bat_hist_count; i++) {
        sum += s_bat_hist[i];
    }
    int avg = (s_bat_hist_count > 0U) ? (int)(sum / (int32_t)s_bat_hist_count) : raw;
    bsp_battery_calc_from_raw(avg, out);
    return (avg >= 0);
}

#endif /* !EPASS_HOST_TEST */

const char *bsp_key_name(epass_key_t k)
{
    switch (k) {
    case EPASS_KEY_0: return "KEY_0";
    case EPASS_KEY_1: return "KEY_1";
    case EPASS_KEY_2: return "KEY_2";
    case EPASS_KEY_3: return "KEY_3";
    case EPASS_KEY_4: return "KEY_4";
    case EPASS_KEY_5: return "KEY_5";
    case EPASS_KEY_6: return "KEY_6";
    default:          return "NONE";
    }
}
