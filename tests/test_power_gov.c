#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "power_gov.h"

static void test_step_down_and_ramp_up(void)
{
    power_gov_policy_t p;
    uint32_t t = 10000U;
    uint32_t idle = 0U;

    power_gov_policy_init(&p, t, POWER_GOV_HIGH_MHZ);

    /* Within 1100 ms event hold window -> must stay at 600 MHz even if 100% idle */
    t += 500U;
    idle += 500U;
    assert(power_gov_policy_eval(&p, t, idle, false, false) == POWER_GOV_HIGH_MHZ);
    assert(p.quiet == 0U);

    /* Advance past 1100 ms event hold */
    t += 700U; /* dt = 1200 ms -> valid boundary */
    idle += 700U;
    p.last_sample = t - 500U;
    p.idle_ticks  = idle - 400U; /* 80% idle */

    /* Need 4 consecutive quiet windows AND >=2500 ms since last_switch (10000) */
    uint32_t mhz = power_gov_policy_eval(&p, t, idle, false, false);
    assert(mhz == POWER_GOV_HIGH_MHZ);
    assert(p.quiet == 1U);
    assert(p.last_idle_pct == 80U);

    for (int i = 2; i <= 3; i++) {
        t += 500U;
        idle += 400U; /* 80% idle */
        mhz = power_gov_policy_eval(&p, t, idle, false, false);
        assert(mhz == POWER_GOV_HIGH_MHZ);
        assert(p.quiet == (uint32_t)i);
    }

    /* 4th quiet window at t = 12700 (now - last_switch = 2700 >= 2500) -> drops to 480 MHz */
    t += 500U;
    idle += 400U;
    mhz = power_gov_policy_eval(&p, t, idle, false, false);
    assert(mhz == POWER_GOV_BALANCED_MHZ);
    p.mhz = mhz;
    p.last_switch = t;

    /* Hysteresis hold band (40% idle: 24% <= idle < 55%) keeps 480 MHz and resets quiet */
    t += 500U;
    idle += 200U;
    mhz = power_gov_policy_eval(&p, t, idle, false, false);
    assert(mhz == POWER_GOV_BALANCED_MHZ);
    assert(p.quiet == 0U);
    assert(p.last_idle_pct == 40U);

    /* Load spike (<24% idle, e.g. 10%) snaps immediately back to 600 MHz */
    t += 500U;
    idle += 50U;
    mhz = power_gov_policy_eval(&p, t, idle, false, false);
    assert(mhz == POWER_GOV_HIGH_MHZ);
    assert(p.quiet == 0U);
    p.mhz = mhz;
    p.last_switch = t;
}

static void test_eco_and_wifi_busy_override(void)
{
    power_gov_policy_t p;
    uint32_t t = 5000U;
    uint32_t idle = 0U;

    power_gov_policy_init(&p, t, POWER_GOV_HIGH_MHZ);
    p.last_event = 0U;
    p.last_switch = 0U;

    /* 4 quiet windows in eco mode -> drops to 336 MHz */
    for (int i = 0; i < 4; i++) {
        t += 500U;
        idle += 450U; /* 90% idle */
        uint32_t mhz = power_gov_policy_eval(&p, t, idle, true, false);
        if (i < 3) {
            assert(mhz == POWER_GOV_HIGH_MHZ);
        } else {
            assert(mhz == POWER_GOV_ECO_MHZ);
            p.mhz = mhz;
            p.last_switch = t;
        }
    }

    /* XR819 Wi-Fi / USB busy flag immediately forces 600 MHz regardless of idle ratio */
    t += 100U;
    idle += 100U;
    assert(power_gov_policy_eval(&p, t, idle, true, true) == POWER_GOV_HIGH_MHZ);
    assert(p.quiet == 0U);
    p.mhz = POWER_GOV_HIGH_MHZ;
    p.last_switch = t;

    /* Busy periods >= 500 ms still refresh last_idle_pct and advance the sample window */
    t += 400U; /* total dt = 500 ms since last sample */
    idle += 280U; /* total free_ticks = 380 / 500 = 76% */
    assert(power_gov_policy_eval(&p, t, idle, true, true) == POWER_GOV_HIGH_MHZ);
    assert(p.quiet == 0U);
    assert(p.last_idle_pct == 76U);
    assert(p.last_sample == t);

    /* Clearing busy resumes clean sampling without a spurious dt > 1200 ms stall */
    t += 500U;
    idle += 420U; /* 84% idle */
    assert(power_gov_policy_eval(&p, t, idle, true, false) == POWER_GOV_HIGH_MHZ);
    assert(p.last_idle_pct == 84U);
    assert(p.quiet == 1U);
}

static void test_stall_and_wraparound(void)
{
    power_gov_policy_t p;
    uint32_t t = 0xFFFFF800U;
    uint32_t idle = 0xFFFFFF00U;

    power_gov_policy_init(&p, t, POWER_GOV_HIGH_MHZ);
    p.last_event = t - 2000U;
    p.last_switch = t - 5000U;
    p.idle_ticks = idle;

    /* Cross 32-bit tick and idle_ticks wraparound cleanly across 4 quiet windows */
    for (int i = 0; i < 4; i++) {
        t += 600U;
        idle += 500U; /* 83% idle */
        uint32_t mhz = power_gov_policy_eval(&p, t, idle, false, false);
        if (i < 3) {
            assert(mhz == POWER_GOV_HIGH_MHZ);
        } else {
            assert(mhz == POWER_GOV_BALANCED_MHZ);
            p.mhz = mhz;
            p.last_switch = t;
        }
    }

    /* Sample stall (dt > 1200 ms) must fail-safe back to 600 MHz */
    t += 1500U;
    idle += 1400U;
    assert(power_gov_policy_eval(&p, t, idle, false, false) == POWER_GOV_HIGH_MHZ);
    assert(p.quiet == 0U);
}

static void test_video_eco_gate(void)
{
    /* Default OFF: never throttle video presentation unless explicitly enabled */
    assert(!power_gov_get_video_eco());
    assert(!power_gov_is_video_eco_active());
    assert(!power_gov_video_eco_eval(false, POWER_GOV_MODE_ECO, POWER_GOV_ECO_MHZ));

    /* Enabled: only active when governor is in ECO mode AND stepped down to <= 336 MHz */
    assert(power_gov_video_eco_eval(true, POWER_GOV_MODE_ECO, POWER_GOV_ECO_MHZ));
    assert(!power_gov_video_eco_eval(true, POWER_GOV_MODE_ECO, POWER_GOV_HIGH_MHZ));
    assert(!power_gov_video_eco_eval(true, POWER_GOV_MODE_AUTO, POWER_GOV_ECO_MHZ));
    assert(!power_gov_video_eco_eval(true, POWER_GOV_MODE_LOCKED, POWER_GOV_ECO_MHZ));

    power_gov_set_video_eco(true);
    assert(power_gov_get_video_eco());
    assert(power_gov_is_video_eco_active());
    power_gov_set_video_eco(false);
    assert(!power_gov_get_video_eco());
}

int main(void)
{
    test_step_down_and_ramp_up();
    test_eco_and_wifi_busy_override();
    test_stall_and_wraparound();
    test_video_eco_gate();
    assert(strcmp(power_gov_mode_name(POWER_GOV_MODE_AUTO), "auto") == 0);
    assert(strcmp(power_gov_mode_name(POWER_GOV_MODE_ECO), "eco") == 0);
    assert(strcmp(power_gov_mode_name(POWER_GOV_MODE_LOCKED), "locked") == 0);
    printf("PASS test_power_gov\n");
    return 0;
}
