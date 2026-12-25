#include "utils/settings.h"
#include "bsp_pwm.h"
#include "syscfg.h"
#include "vfs_storage.h"
#include <string.h>

settings_t g_settings;

void settings_init(settings_t *settings)
{
    if (!settings) {
        return;
    }
    memset(settings, 0, sizeof(*settings));
    pthread_mutex_init(&settings->mtx, NULL);

    syscfg_data_t *c = vfs_get_syscfg();
    settings->magic = SETTINGS_MAGIC;
    settings->version = SETTINGS_VERSION;
    settings->brightness = c ? c->brightness : 6;
    settings->switch_interval = c ? (sw_interval_t)c->switch_interval : sw_interval_t_SW_INTERVAL_3MIN;
    settings->switch_mode = c ? (sw_mode_t)c->switch_mode : sw_mode_t_SW_MODE_SEQUENCE;
    settings->usb_mode = c ? (usb_mode_t)c->usb_mode : (usb_mode_t)5; /* USB_SVC_MODE_EPASS */
    if (c) {
        settings->ctrl_word.lowbat_trip = (c->ctrl_word & (1U << 0)) ? 1U : 0U;
        settings->ctrl_word.no_intro_block = (c->ctrl_word & (1U << 1)) ? 1U : 0U;
        settings->ctrl_word.no_overlay_block = (c->ctrl_word & (1U << 2)) ? 1U : 0U;
    }
}

void settings_update(settings_t *settings)
{
    if (!settings) {
        return;
    }
    syscfg_data_t *c = vfs_get_syscfg();
    if (c) {
        c->brightness = settings->brightness;
        c->switch_interval = (uint32_t)settings->switch_interval;
        c->switch_mode = (uint32_t)settings->switch_mode;
        c->usb_mode = (uint32_t)settings->usb_mode;
        c->ctrl_word = ((uint32_t)settings->ctrl_word.lowbat_trip << 0) |
                       ((uint32_t)settings->ctrl_word.no_intro_block << 1) |
                       ((uint32_t)settings->ctrl_word.no_overlay_block << 2);
        (void)vfs_save_syscfg();
    }
    bsp_pwm0_set_brightness_level(settings->brightness);
}

void settings_set_usb_mode(usb_mode_t usb_mode)
{
    settings_lock(&g_settings);
    g_settings.usb_mode = usb_mode;
    settings_update(&g_settings);
    settings_unlock(&g_settings);
}

void settings_lock(settings_t *settings)
{
    if (settings) {
        pthread_mutex_lock(&settings->mtx);
    }
}

void settings_unlock(settings_t *settings)
{
    if (settings) {
        pthread_mutex_unlock(&settings->mtx);
    }
}

void settings_destroy(settings_t *settings)
{
    if (settings) {
        pthread_mutex_destroy(&settings->mtx);
    }
}

void log_settings(settings_t *settings)
{
    (void)settings;
}
