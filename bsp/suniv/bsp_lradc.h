#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    EPASS_KEY_NONE = 0,
    EPASS_KEY_0    = 1, /* Power / menu on v0.6 */
    EPASS_KEY_1    = 2,
    EPASS_KEY_2    = 3,
    EPASS_KEY_3    = 4,
    EPASS_KEY_4    = 5,
    EPASS_KEY_5    = 6,
    EPASS_KEY_6    = 7,
} epass_key_t;

/* Calibrated GPADC battery info (PA0, 2294/1000 divider, 5-point Li-ion OCV) */
#define BSP_BAT_CHARGING_THRESH_MV 4370U /* Matches upstream epass.dtsi raw=2600 */
#define BSP_BAT_PRESENT_MIN_MV     500U
#define BSP_BAT_PRESENT_MAX_MV     4600U /* Single-cell Li-ion upper bound; higher = floating/saturated */
#define BSP_BAT_SATURATED_RAW      4090  /* 12-bit GPADC full-scale saturation threshold */

typedef struct {
    int      raw;               /* 12-bit GPADC raw sample (0..4095, -1 on err) */
    uint32_t voltage_mv;        /* Calibrated battery rail voltage in mV */
    int      percent;           /* 0..100 OCV interpolated percentage */
    bool     present;           /* False if ADC unconnected (<500 mV) or saturated/floating (>4600 mV) */
    bool     charging;          /* True if present && voltage_mv >= 4370 mV */
    bool     capacity_reliable; /* False while charging or absent on ADC-only divider */
} bsp_battery_info_t;

void bsp_lradc_init(void);
uint32_t bsp_lradc_read_raw(void);
uint32_t bsp_lradc_read_mv(void);
epass_key_t bsp_lradc_poll_key(uint32_t board_rev);

void bsp_gpadc_init(void);
void bsp_gpadc_init_for_board(uint32_t board_rev);
int  bsp_gpadc_read_battery_raw(void);
void bsp_battery_calc_from_raw(int raw, bsp_battery_info_t *out);
bool bsp_battery_read(bsp_battery_info_t *out);
const char *bsp_key_name(epass_key_t k);
