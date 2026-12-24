#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CPU frequency operating points (PLL_CPU = 24 * N MHz; AHB/APB/DRAM/SDIO unchanged) */
#define POWER_GOV_HIGH_MHZ       600U
#define POWER_GOV_BALANCED_MHZ   480U
#define POWER_GOV_ECO_MHZ        336U

/* Hysteresis & timing thresholds (1 kHz FreeRTOS tick = 1 ms) */
#define POWER_GOV_EVENT_HOLD_MS  1100U
#define POWER_GOV_SAMPLE_MIN_MS  500U
#define POWER_GOV_SAMPLE_MAX_MS  1200U
#define POWER_GOV_RAMP_IDLE_PCT  24U
#define POWER_GOV_DROP_IDLE_PCT  55U
#define POWER_GOV_QUIET_WINDOWS  4U
#define POWER_GOV_SWITCH_HOLD_MS 2500U

/* Busy source bitmask reported in power_gov_status_t.busy_mask */
#define POWER_BUSY_UI            (1U << 0)
#define POWER_BUSY_USB           (1U << 1)
#define POWER_BUSY_WIFI          (1U << 2)
#define POWER_BUSY_NET           (1U << 3)
#define POWER_BUSY_APP           (1U << 4)
#define POWER_BUSY_EVENT         (1U << 5)

typedef enum {
    POWER_GOV_MODE_AUTO   = 0, /* 600 <-> 480 MHz dynamic scaling */
    POWER_GOV_MODE_ECO    = 1, /* 600 <-> 336 MHz aggressive power saving */
    POWER_GOV_MODE_LOCKED = 2, /* Manual fixed frequency (e.g. CLI oc / power lock) */
} power_gov_mode_t;

typedef struct {
    uint32_t last_event;
    uint32_t last_sample;
    uint32_t idle_ticks;
    uint32_t last_switch;
    uint32_t mhz;
    uint32_t quiet;
    uint32_t last_idle_pct;
} power_gov_policy_t;

typedef struct {
    power_gov_mode_t mode;
    uint32_t         current_mhz;
    uint32_t         target_mhz;
    uint32_t         idle_pct;
    uint32_t         idle_ticks;
    uint32_t         wfi_count;
    uint32_t         switch_count;
    uint32_t         busy_mask;
    bool             video_eco;
} power_gov_status_t;

/* Pure policy state machine (host-testable, wrap-safe unsigned 32-bit tick math) */
void     power_gov_policy_init(power_gov_policy_t *p, uint32_t now_tick, uint32_t init_mhz);
uint32_t power_gov_policy_eval(power_gov_policy_t *p,
                               uint32_t now_tick,
                               uint32_t idle_ticks,
                               bool eco,
                               bool busy);

const char *power_gov_mode_name(power_gov_mode_t mode);

/* Optional 15 Hz video presentation eco throttle (default OFF; active only in ECO @ <=336 MHz) */
void     power_gov_set_video_eco(bool enable);
bool     power_gov_get_video_eco(void);
bool     power_gov_video_eco_eval(bool enabled, power_gov_mode_t mode, uint32_t current_mhz);
bool     power_gov_is_video_eco_active(void);

#ifndef EPASS_HOST_TEST
/* Runtime FreeRTOS + ARM926EJ-S integration */
void     power_gov_notify_event(void);
void     power_gov_boost_now(void);
void     power_gov_tick(bool ui_busy);
void     power_gov_set_mode(power_gov_mode_t mode);
uint32_t power_gov_lock_mhz(uint32_t mhz);
void     power_gov_get_status(power_gov_status_t *out);
#endif

#ifdef __cplusplus
}
#endif
