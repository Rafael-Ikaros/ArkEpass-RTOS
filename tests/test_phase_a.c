#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bsp_lradc.h"
#include "bsp_disp.h"
#include "bsp_cedrus.h"

static void test_battery_ocv_and_charging(void)
{
    bsp_battery_info_t bi;

    /* Invalid / negative raw */
    bsp_battery_calc_from_raw(-1, &bi);
    assert(!bi.present && !bi.charging && bi.percent == 0);

    /* Unconnected / 0 mV */
    bsp_battery_calc_from_raw(0, &bi);
    assert(!bi.present && !bi.charging && bi.percent == 0);

    /* Empty 3600 mV -> raw ~= 3600 * 4095000 / 6882000 = 2142 */
    bsp_battery_calc_from_raw(2142, &bi);
    assert(bi.present && !bi.charging && bi.capacity_reliable);
    assert(bi.voltage_mv >= 3598U && bi.voltage_mv <= 3602U);
    assert(bi.percent == 0);

    /* Midpoint 3900 mV -> raw ~= 2321 -> 50% */
    bsp_battery_calc_from_raw(2321, &bi);
    assert(bi.present && !bi.charging && bi.capacity_reliable);
    assert(bi.voltage_mv >= 3898U && bi.voltage_mv <= 3902U);
    assert(bi.percent == 50);

    /* Full 4200 mV -> raw ~= 2499 -> 100% */
    bsp_battery_calc_from_raw(2499, &bi);
    assert(bi.present && !bi.charging && bi.capacity_reliable);
    assert(bi.voltage_mv >= 4198U && bi.voltage_mv <= 4202U);
    assert(bi.percent == 100);

    /* Charging threshold raw = 2600 -> 4370 mV -> charging=true, capacity_reliable=false */
    bsp_battery_calc_from_raw(2600, &bi);
    assert(bi.present && bi.charging && !bi.capacity_reliable);
    assert(bi.voltage_mv == 4370U);

    /* Monotonic sweep across OCV curve */
    int prev_pct = -1;
    for (int raw = 2100; raw <= 2550; raw += 10) {
        bsp_battery_calc_from_raw(raw, &bi);
        assert(bi.percent >= prev_pct);
        prev_pct = bi.percent;
    }
    printf("[PASS] test_battery_ocv_and_charging\n");
}

static uint32_t count_bits(const uint32_t pat[DISP_HWC_WORDS])
{
    uint32_t total = 0;
    for (uint32_t i = 0; i < DISP_HWC_WORDS; i++) {
        uint32_t v = pat[i];
        while (v) {
            total += v & 1U;
            v >>= 1;
        }
    }
    return total;
}

static void test_hwc_battery_bitmap(void)
{
    uint32_t pat0[DISP_HWC_WORDS], pat50[DISP_HWC_WORDS], pat100[DISP_HWC_WORDS];
    uint32_t pat_chrg[DISP_HWC_WORDS], pat_flip[DISP_HWC_WORDS];

    bsp_hwc_battery_render_bitmap(pat0, 0, false, true, false);
    bsp_hwc_battery_render_bitmap(pat50, 50, false, true, false);
    bsp_hwc_battery_render_bitmap(pat100, 100, false, true, false);
    bsp_hwc_battery_render_bitmap(pat_chrg, 50, true, false, false);
    bsp_hwc_battery_render_bitmap(pat_flip, 50, false, true, true);

    uint32_t b0 = count_bits(pat0);
    uint32_t b50 = count_bits(pat50);
    uint32_t b100 = count_bits(pat100);
    uint32_t bchrg = count_bits(pat_chrg);

    /* Outline + digits must be non-empty, and higher charge fills more pixels */
    assert(b0 > 100U);
    assert(b50 > b0);
    assert(b100 > b50);
    assert(bchrg > 100U);
    assert(memcmp(pat_chrg, pat50, sizeof(pat50)) != 0);

    /* Y-flip must mirror row r with row 63-r exactly */
    for (uint32_t r = 0; r < DISP_HWC_H; r++) {
        uint32_t m = DISP_HWC_H - 1U - r;
        assert(pat_flip[r * 2U] == pat50[m * 2U]);
        assert(pat_flip[r * 2U + 1U] == pat50[m * 2U + 1U]);
    }
    printf("[PASS] test_hwc_battery_bitmap (b0=%u b50=%u b100=%u bchrg=%u)\n",
           b0, b50, b100, bchrg);
}

static void test_cedrus_sdrot_logic(void)
{
    uint32_t op = 99U;

    /* Pure angles */
    assert(bsp_cedrus_sdrot_normalize_op(0, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_0);
    assert(bsp_cedrus_sdrot_normalize_op(90, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_90);
    assert(bsp_cedrus_sdrot_normalize_op(180, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_180);
    assert(bsp_cedrus_sdrot_normalize_op(270, false, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_270);

    /* Mirrors and compositions */
    assert(bsp_cedrus_sdrot_normalize_op(0, true, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_HMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(0, false, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_VMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(0, true, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_180);
    assert(bsp_cedrus_sdrot_normalize_op(180, true, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_0);
    assert(bsp_cedrus_sdrot_normalize_op(180, true, false, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_VMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(180, false, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_HMIRROR);
    assert(bsp_cedrus_sdrot_normalize_op(90, true, true, &op) == 0 && op == BSP_CEDRUS_SDROT_OP_270);

    /* Forbidden unverified combinations (op 6/7) and bad angles */
    assert(bsp_cedrus_sdrot_normalize_op(90, true, false, &op) != 0);
    assert(bsp_cedrus_sdrot_normalize_op(270, false, true, &op) != 0);
    assert(bsp_cedrus_sdrot_normalize_op(45, false, false, &op) != 0);

    /* Never sets bit 4 (bus-hang guard) */
    for (uint32_t a = 0; a < 360; a += 90) {
        for (int hf = 0; hf <= 1; hf++) {
            for (int vf = 0; vf <= 1; vf++) {
                if (bsp_cedrus_sdrot_normalize_op(a, hf != 0, vf != 0, &op) == 0) {
                    assert(op <= 5U);
                }
            }
        }
    }

    /* ST12 buffer geometry for 360x640 and 640x360 */
    uint32_t stride = 0, uv = 0, sz = 0;
    bsp_cedrus_st12_layout(360, 640, &stride, &uv, &sz);
    assert(stride == 384U);
    assert(uv == 384U * 640U);
    assert(sz == 384U * 640U + (384U * 640U) / 2U);

    bsp_cedrus_st12_layout(640, 360, &stride, &uv, &sz);
    assert(stride == 640U);
    assert(uv == 640U * 384U);
    assert(sz == 640U * 384U + (640U * 384U) / 2U);

    printf("[PASS] test_cedrus_sdrot_logic\n");
}

int main(void)
{
    test_battery_ocv_and_charging();
    test_hwc_battery_bitmap();
    test_cedrus_sdrot_logic();
    printf("ALL PHASE A HOST TESTS PASSED\n");
    return 0;
}
