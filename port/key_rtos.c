#include <string.h>
#include "FreeRTOS.h"
#include "portmacro.h"
#include "task.h"

#include "bsp_i2c.h"
#include "bsp_lradc.h"
#include "key_rtos.h"
#include "power_gov.h"
#include "syscfg.h"
#include "ui_screens/screen_manager.h"
#include "vfs_storage.h"

#define KEY_QUEUE_CAP 16U
#define KEY_REPEAT_INITIAL_MS  380U
#define KEY_REPEAT_INTERVAL_MS 110U

typedef struct {
    uint32_t key;
    bool     pressed;
} key_evt_t;

static lv_indev_t *s_indev = NULL;
static volatile bool s_muted = false;
static volatile bool s_wait_release = false;
static epass_key_t s_prev_hw = EPASS_KEY_NONE;
static bool s_repeat_active = false;
static bool s_repeat_fired = false;
static TickType_t s_repeat_tick = 0;
static uint32_t s_last_lv_key = 0;
static lv_indev_state_t s_last_lv_state = LV_INDEV_STATE_RELEASED;

static void reset_key_repeat(void)
{
    s_repeat_active = false;
    s_repeat_fired = false;
    s_repeat_tick = 0;
}

static key_evt_t s_q[KEY_QUEUE_CAP];
static volatile uint32_t s_q_head = 0;
static volatile uint32_t s_q_tail = 0;
static volatile bool s_remote_activity = false;

static void q_push(uint32_t key, bool pressed)
{
    taskENTER_CRITICAL();
    uint32_t next = (s_q_head + 1U) % KEY_QUEUE_CAP;
    if (next != s_q_tail) {
        s_q[s_q_head].key = key;
        s_q[s_q_head].pressed = pressed;
        s_q_head = next;
    }
    taskEXIT_CRITICAL();
}

static bool q_pop(key_evt_t *out)
{
    bool ok = false;
    taskENTER_CRITICAL();
    if (s_q_tail != s_q_head) {
        *out = s_q[s_q_tail];
        s_q_tail = (s_q_tail + 1U) % KEY_QUEUE_CAP;
        ok = true;
    }
    taskEXIT_CRITICAL();
    return ok;
}

static uint32_t map_hw_key(epass_key_t k)
{
    switch (k) {
        case EPASS_KEY_1: return LV_KEY_LEFT;
        case EPASS_KEY_2: return LV_KEY_RIGHT;
        case EPASS_KEY_3: return LV_KEY_ENTER;
        case EPASS_KEY_4: return LV_KEY_ESC;
        default:          return 0;
    }
}

void key_rtos_mute(bool muted)
{
    taskENTER_CRITICAL();
    s_muted = muted;
    s_q_head = s_q_tail = 0;
    reset_key_repeat();
    if (!muted) {
        /* Wait until the user physically releases any key held while exiting a native app
         * (e.g. KEY3 on Quick Start "开始使用通行证") so it never leaks into SCREEN_SPINNER. */
        s_wait_release = true;
    }
    taskEXIT_CRITICAL();
}

void key_rtos_inject(uint32_t lv_key)
{
    if (lv_key != 0) {
        s_remote_activity = true;
        power_gov_notify_event();
    }
    if (lv_key == 0 || s_muted) {
        return;
    }
    q_push(lv_key, true);
    q_push(lv_key, false);
}

void key_rtos_notify_remote_activity(void)
{
    s_remote_activity = true;
    power_gov_notify_event();
}

void key_rtos_clear_pending(void)
{
    taskENTER_CRITICAL();
    s_q_head = s_q_tail = 0;
    s_remote_activity = false;
    taskEXIT_CRITICAL();
}

bool key_rtos_has_pending(void)
{
    bool pending;
    taskENTER_CRITICAL();
    pending = (s_q_tail != s_q_head) || s_remote_activity;
    taskEXIT_CRITICAL();
    return pending;
}

static void key_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;

    syscfg_data_t *cfg = vfs_get_syscfg();
    uint32_t rev = cfg ? cfg->board_rev : EPASS_BOARD_REV_0_5;
    epass_key_t raw_hw = bsp_lradc_poll_key(rev);
    TickType_t now_tick = xTaskGetTickCount();

    /* Require 2 identical samples to filter analog transition glitches */
    static epass_key_t s_debounce_last = EPASS_KEY_NONE;
    static epass_key_t s_hw_stable = EPASS_KEY_NONE;
    if (raw_hw == s_debounce_last) {
        s_hw_stable = raw_hw;
    }
    s_debounce_last = raw_hw;
    epass_key_t hw = s_hw_stable;

    /* Dedicated press/hold timing for EPASS_KEY_0 (Power button, LRADC 0mV on v0.6):
     *   - hold >= 800 ms -> EPASS_LV_KEY_PWR_LONG  (opens Power Dialog: Cancel/Reboot/PowerOff)
     *   - release < 800 ms -> EPASS_LV_KEY_PWR_SHORT (dismiss dialog / return to playback; never opens menu)
     *   - s_pwr_wait_idle: after any KEY0 activity, suppress adjacent LRADC ladder steps
     *     (especially KEY4/ESC at 444mV) until LRADC returns cleanly to NONE. */
    static bool s_pwr_down = false;
    static bool s_pwr_long_fired = false;
    static bool s_pwr_wait_idle = false;
    static TickType_t s_pwr_down_tick = 0;

    if (s_wait_release) {
        reset_key_repeat();
        if (hw == EPASS_KEY_NONE && raw_hw == EPASS_KEY_NONE) {
            s_wait_release = false;
            s_prev_hw = EPASS_KEY_NONE;
            s_pwr_down = false;
            s_pwr_long_fired = false;
            s_pwr_wait_idle = false;
        }
        s_last_lv_key = 0;
        s_last_lv_state = LV_INDEV_STATE_RELEASED;
        data->key = 0;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (s_pwr_wait_idle && !s_pwr_down) {
        reset_key_repeat();
        if (hw == EPASS_KEY_NONE && raw_hw == EPASS_KEY_NONE) {
            s_pwr_wait_idle = false;
            s_prev_hw = EPASS_KEY_NONE;
        }
    } else if (hw != s_prev_hw) {
        reset_key_repeat();
        if (s_prev_hw == EPASS_KEY_0) {
            if (s_pwr_down && !s_pwr_long_fired) {
                q_push(EPASS_LV_KEY_PWR_SHORT, true);
                q_push(EPASS_LV_KEY_PWR_SHORT, false);
            }
            s_pwr_down = false;
            s_pwr_long_fired = false;
            if (hw == EPASS_KEY_NONE && raw_hw == EPASS_KEY_NONE) {
                s_pwr_wait_idle = false;
            } else {
                s_pwr_wait_idle = true;
            }
            s_prev_hw = EPASS_KEY_NONE;
        } else {
            if (s_prev_hw != EPASS_KEY_NONE) {
                uint32_t oldk = map_hw_key(s_prev_hw);
                if (oldk != 0) {
                    q_push(oldk, false);
                }
            }
            if (hw == EPASS_KEY_0) {
                s_pwr_down = true;
                s_pwr_long_fired = false;
                s_pwr_wait_idle = true;
                s_pwr_down_tick = now_tick;
            } else if (hw != EPASS_KEY_NONE) {
                uint32_t newk = map_hw_key(hw);
                if (newk != 0) {
                    q_push(newk, true);
                }
                if (hw == EPASS_KEY_1 || hw == EPASS_KEY_2) {
                    s_repeat_active = true;
                    s_repeat_fired = false;
                    s_repeat_tick = now_tick;
                }
            }
            s_prev_hw = hw;
        }
    } else if (s_pwr_down && !s_pwr_long_fired &&
               (now_tick - s_pwr_down_tick) >= pdMS_TO_TICKS(800)) {
        s_pwr_long_fired = true;
        q_push(EPASS_LV_KEY_PWR_LONG, true);
        q_push(EPASS_LV_KEY_PWR_LONG, false);
    } else if (s_repeat_active && !s_muted && !s_pwr_wait_idle &&
               (hw == EPASS_KEY_1 || hw == EPASS_KEY_2)) {
        if (screens_current() == SCREEN_SPINNER) {
            /* Disable hold-to-repeat on standby playback screen to avoid rapid operator switching */
            reset_key_repeat();
        } else {
            TickType_t delay = s_repeat_fired
                ? pdMS_TO_TICKS(KEY_REPEAT_INTERVAL_MS)
                : pdMS_TO_TICKS(KEY_REPEAT_INITIAL_MS);
            if ((now_tick - s_repeat_tick) >= delay) {
                uint32_t rep_key = map_hw_key(hw);
                if (rep_key != 0) {
                    q_push(rep_key, true);
                }
                s_repeat_fired = true;
                s_repeat_tick = now_tick;
            }
        }
    }

    /* Optional CardKB (I2C 0x5F) polling every ~50ms when present */
    static TickType_t s_last_kb_tick = 0;
    if ((now_tick - s_last_kb_tick) >= pdMS_TO_TICKS(50)) {
        s_last_kb_tick = now_tick;
        uint8_t kb = bsp_cardkb_read_key();
        if (kb != 0U) {
            uint32_t mapped = 0U;
            if (kb == 0xB4U || kb == 0xB5U)      mapped = LV_KEY_LEFT;
            else if (kb == 0xB6U || kb == 0xB7U) mapped = LV_KEY_RIGHT;
            else if (kb == 0x0DU)                mapped = LV_KEY_ENTER;
            else if (kb == 0x1BU || kb == 0x08U) mapped = LV_KEY_ESC;
            if (mapped != 0U) {
                q_push(mapped, true);
                q_push(mapped, false);
            }
        }
    }

    if (s_muted) {
        reset_key_repeat();
        key_evt_t dummy;
        while (q_pop(&dummy)) {
        }
        s_last_lv_key = 0;
        s_last_lv_state = LV_INDEV_STATE_RELEASED;
        data->key = 0;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    static bool s_consumed = false;
    int16_t enc_diff = 0;

    key_evt_t ev;
    if (q_pop(&ev)) {
        if (ev.key == EPASS_LV_KEY_PWR_SHORT || ev.key == EPASS_LV_KEY_PWR_LONG) {
            if (ev.pressed) {
                extern void ui_battery_notify_key_activity(void);
                ui_battery_notify_key_activity();
                power_gov_boost_now();
                if (ev.key == EPASS_LV_KEY_PWR_LONG) {
                    screens_power_long();
                } else {
                    screens_power_short();
                }
            }
            s_consumed = true;
            s_last_lv_key = 0;
            s_last_lv_state = LV_INDEV_STATE_RELEASED;
        } else if (ev.pressed) {
            extern void ui_battery_notify_key_activity(void);
            ui_battery_notify_key_activity();
            power_gov_boost_now();
            if (screens_handle_key(ev.key)) {
                /* Consumed directly by Next screen custom key handler */
                s_consumed = true;
                s_last_lv_key = 0;
                s_last_lv_state = LV_INDEV_STATE_RELEASED;
            } else {
                /* Forward to LVGL group (SCREEN_CONFIRM / SCREEN_USBSELECT) */
                s_consumed = false;
                if (ev.key == LV_KEY_LEFT) {
                    enc_diff = -1;
                    s_last_lv_key = 0;
                    s_last_lv_state = LV_INDEV_STATE_RELEASED;
                } else if (ev.key == LV_KEY_RIGHT) {
                    enc_diff = 1;
                    s_last_lv_key = 0;
                    s_last_lv_state = LV_INDEV_STATE_RELEASED;
                } else if (ev.key == LV_KEY_ENTER) {
                    s_last_lv_key = LV_KEY_ENTER;
                    s_last_lv_state = LV_INDEV_STATE_PRESSED;
                } else {
                    s_last_lv_key = ev.key;
                    s_last_lv_state = LV_INDEV_STATE_RELEASED;
                }
            }
        } else {
            if (!s_consumed && ev.key == LV_KEY_ENTER) {
                s_last_lv_key = LV_KEY_ENTER;
                s_last_lv_state = LV_INDEV_STATE_RELEASED;
            }
            s_consumed = false;
        }
    }

    data->enc_diff = enc_diff;
    data->key = s_last_lv_key;
    data->state = s_last_lv_state;
}

void key_rtos_init(void)
{
    if (s_indev) {
        return;
    }
    s_prev_hw = EPASS_KEY_NONE;
    reset_key_repeat();
    s_last_lv_key = 0;
    s_last_lv_state = LV_INDEV_STATE_RELEASED;
    s_muted = false;
    s_q_head = s_q_tail = 0;

    s_indev = lv_indev_create();
    lv_indev_set_type(s_indev, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_read_cb(s_indev, key_read_cb);
}

void key_rtos_destroy(void)
{
    if (s_indev) {
        lv_indev_delete(s_indev);
        s_indev = NULL;
    }
}

lv_indev_t *key_rtos_get_indev(void)
{
    return s_indev;
}
