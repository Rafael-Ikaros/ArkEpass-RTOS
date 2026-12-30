#include "power_gov.h"

#include <string.h>

void power_gov_policy_init(power_gov_policy_t *p, uint32_t now_tick, uint32_t init_mhz)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->last_event  = now_tick;
    p->last_sample = now_tick;
    p->last_switch = now_tick;
    p->mhz         = init_mhz ? init_mhz : POWER_GOV_HIGH_MHZ;
}

uint32_t power_gov_policy_eval(power_gov_policy_t *p,
                               uint32_t now_tick,
                               uint32_t idle_ticks,
                               bool eco,
                               bool busy)
{
    if (!p) {
        return POWER_GOV_HIGH_MHZ;
    }

    bool held = busy || ((uint32_t)(now_tick - p->last_event) < POWER_GOV_EVENT_HOLD_MS);
    uint32_t dt = now_tick - p->last_sample;
    if (dt < POWER_GOV_SAMPLE_MIN_MS) {
        if (held) {
            p->quiet = 0U;
            return POWER_GOV_HIGH_MHZ;
        }
        return p->mhz;
    }

    uint32_t free_ticks = idle_ticks - p->idle_ticks;
    p->last_sample = now_tick;
    p->idle_ticks  = idle_ticks;

    if (dt > POWER_GOV_SAMPLE_MAX_MS || free_ticks > dt) {
        p->quiet = 0U;
        p->last_idle_pct = 0U;
        return POWER_GOV_HIGH_MHZ;
    }

    uint32_t idle_pct = (free_ticks * 100U) / dt;
    p->last_idle_pct = idle_pct;

    if (held) {
        p->quiet = 0U;
        return POWER_GOV_HIGH_MHZ;
    }

    if (free_ticks * 100U < dt * POWER_GOV_RAMP_IDLE_PCT) {
        p->quiet = 0U;
        return POWER_GOV_HIGH_MHZ;
    }
    if (free_ticks * 100U < dt * POWER_GOV_DROP_IDLE_PCT) {
        p->quiet = 0U;
        return p->mhz;
    }

    if (p->quiet < POWER_GOV_QUIET_WINDOWS) {
        p->quiet++;
    }
    if (p->quiet < POWER_GOV_QUIET_WINDOWS ||
        (uint32_t)(now_tick - p->last_switch) < POWER_GOV_SWITCH_HOLD_MS) {
        return p->mhz;
    }

    return eco ? POWER_GOV_ECO_MHZ : POWER_GOV_BALANCED_MHZ;
}

static bool s_video_eco = false;

void power_gov_set_video_eco(bool enable)
{
    s_video_eco = enable;
}

bool power_gov_get_video_eco(void)
{
    return s_video_eco;
}

bool power_gov_video_eco_eval(bool enabled, power_gov_mode_t mode, uint32_t current_mhz)
{
    return enabled && mode == POWER_GOV_MODE_ECO && current_mhz <= POWER_GOV_ECO_MHZ;
}

const char *power_gov_mode_name(power_gov_mode_t mode)
{
    switch (mode) {
    case POWER_GOV_MODE_AUTO:   return "auto";
    case POWER_GOV_MODE_ECO:    return "eco";
    case POWER_GOV_MODE_LOCKED: return "locked";
    default:                    return "unknown";
    }
}

#ifndef EPASS_HOST_TEST

#include "FreeRTOS.h"
#include "task.h"

#include "bsp_ccu.h"
#include "epass_apps/epass_apps_rtos.h"
#include "net_service.h"
#include "usb_service.h"
#include "wifi/wifi_sta.h"

static volatile uint32_t  s_idle_ticks = 0U;
static volatile uint32_t  s_wfi_count  = 0U;
static power_gov_policy_t s_pol        = { .mhz = POWER_GOV_HIGH_MHZ };
/* Default LOCKED @ 600 MHz (keep ARM926 WFI idle power-saving, avoid runtime PLL_CPU
 * re-locking while DEBE/DEFE/VE DMA is active; CLI oc/power remains available). */
static power_gov_mode_t   s_mode       = POWER_GOV_MODE_LOCKED;
static uint32_t           s_locked_mhz = POWER_GOV_HIGH_MHZ;
static uint32_t           s_switches   = 0U;
static uint32_t           s_last_busy  = 0U;
static bool               s_inited     = false;

static void power_gov_ensure_init(uint32_t now_tick)
{
    if (!s_inited) {
        uint32_t cur_mhz = bsp_ccu_get_cpu_hz() / 1000000UL;
        if (cur_mhz < 48U) cur_mhz = POWER_GOV_HIGH_MHZ;
        power_gov_policy_init(&s_pol, now_tick, cur_mhz);
        s_pol.idle_ticks = s_idle_ticks;
        s_inited = true;
    }
}

static uint32_t power_gov_apply_mhz(uint32_t target_mhz, uint32_t now_tick)
{
    taskENTER_CRITICAL();
    uint32_t actual_hz = bsp_ccu_set_cpu_mhz(target_mhz);
    taskEXIT_CRITICAL();

    uint32_t actual_mhz = actual_hz / 1000000UL;
    if (actual_mhz != s_pol.mhz) {
        s_switches++;
        s_pol.last_switch = now_tick;
    }
    s_pol.mhz = actual_mhz;
    return actual_hz;
}

/* FreeRTOS Idle Task Hook: ARM926EJ-S Drain Write Buffer + Wait For Interrupt.
 * Halts only the CPU core clock until any enabled IRQ (Timer0 1ms tick, XR819 PE3 WIRQ,
 * USB OTG, DEBE VSync, UART0) wakes the core. AHB/APB/DRAM/SDIO/DMA stay active. */
void vApplicationIdleHook(void)
{
    uint32_t zero = 0U;
    uint32_t before = (uint32_t)xTaskGetTickCount();

    __asm__ volatile (
        "mcr p15, 0, %0, c7, c10, 4\n\t"
        "mcr p15, 0, %0, c7, c0, 4"
        :
        : "r"(zero)
        : "memory"
    );

    /* Count at most one tick per wake: higher-priority tasks may preempt Idle for many ms. */
    if ((uint32_t)xTaskGetTickCount() != before) {
        s_idle_ticks++;
    }
    s_wfi_count++;
}

void power_gov_notify_event(void)
{
    uint32_t now = (uint32_t)xTaskGetTickCount();
    power_gov_ensure_init(now);
    s_pol.last_event = now;
    s_pol.quiet = 0U;
}

void power_gov_boost_now(void)
{
    uint32_t now = (uint32_t)xTaskGetTickCount();
    power_gov_ensure_init(now);
    s_pol.last_event = now;
    s_pol.quiet = 0U;
    if (s_mode != POWER_GOV_MODE_LOCKED && s_pol.mhz != POWER_GOV_HIGH_MHZ) {
        (void)power_gov_apply_mhz(POWER_GOV_HIGH_MHZ, now);
    }
}

void power_gov_tick(bool ui_busy)
{
    uint32_t now = (uint32_t)xTaskGetTickCount();
    power_gov_ensure_init(now);

    uint32_t mask = 0U;
    if (ui_busy)                           mask |= POWER_BUSY_UI;
    if (usb_service_is_transfer_active())  mask |= POWER_BUSY_USB;
    if (wifi_sta_is_active())              mask |= POWER_BUSY_WIFI;
    if (net_service_is_busy())             mask |= POWER_BUSY_NET;
    if (epass_apps_is_running())           mask |= POWER_BUSY_APP;
    if ((uint32_t)(now - s_pol.last_event) < POWER_GOV_EVENT_HOLD_MS) {
        mask |= POWER_BUSY_EVENT;
    }
    s_last_busy = mask;

    if (s_mode == POWER_GOV_MODE_LOCKED) {
        /* Keep last_idle_pct live for CLI/status telemetry without altering CPU clock */
        (void)power_gov_policy_eval(&s_pol, now, s_idle_ticks, false, true);
        return;
    }

    uint32_t target = power_gov_policy_eval(
        &s_pol,
        now,
        s_idle_ticks,
        s_mode == POWER_GOV_MODE_ECO,
        (mask & ~POWER_BUSY_EVENT) != 0U
    );

    if (target != s_pol.mhz) {
        (void)power_gov_apply_mhz(target, now);
    }
}

void power_gov_set_mode(power_gov_mode_t mode)
{
    uint32_t now = (uint32_t)xTaskGetTickCount();
    power_gov_ensure_init(now);
    s_mode = mode;
    s_pol.quiet = 0U;
    s_pol.last_sample = now;
    s_pol.idle_ticks = s_idle_ticks;

    if (mode == POWER_GOV_MODE_LOCKED) {
        if (s_pol.mhz != s_locked_mhz) {
            (void)power_gov_apply_mhz(s_locked_mhz, now);
        }
    } else if (s_pol.mhz != POWER_GOV_HIGH_MHZ) {
        /* Re-entering auto/eco starts cleanly at 600 MHz and steps down after hysteresis */
        (void)power_gov_apply_mhz(POWER_GOV_HIGH_MHZ, now);
    }
}

uint32_t power_gov_lock_mhz(uint32_t mhz)
{
    uint32_t now = (uint32_t)xTaskGetTickCount();
    power_gov_ensure_init(now);
    s_mode = POWER_GOV_MODE_LOCKED;
    uint32_t actual_hz = power_gov_apply_mhz(mhz, now);
    s_locked_mhz = actual_hz / 1000000UL;
    return actual_hz;
}

void power_gov_get_status(power_gov_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->mode         = s_mode;
    out->current_mhz  = bsp_ccu_get_cpu_hz() / 1000000UL;
    out->target_mhz   = (s_mode == POWER_GOV_MODE_LOCKED) ? s_locked_mhz : s_pol.mhz;
    out->idle_pct     = s_pol.last_idle_pct;
    out->idle_ticks   = s_idle_ticks;
    out->wfi_count    = s_wfi_count;
    out->switch_count = s_switches;
    out->busy_mask    = s_last_busy;
    out->video_eco    = s_video_eco;
}

bool power_gov_is_video_eco_active(void)
{
    return power_gov_video_eco_eval(s_video_eco, s_mode, s_pol.mhz);
}

#else

bool power_gov_is_video_eco_active(void)
{
    return s_video_eco;
}

#endif /* !EPASS_HOST_TEST */
