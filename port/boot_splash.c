#include "boot_splash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EPASS_HOST_TEST
#include "FreeRTOS.h"
#include "task.h"
#include "bsp_ccu.h"
#include "bsp_disp.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "boot_splash_defaults.h"
#include "ff.h"
#include "plat_soc.h"
#include "utils/stb_image.h"
#include "vfs_storage.h"

extern const uint8_t blob_boot_logo_zlib_start[];
extern const uint8_t blob_boot_logo_zlib_end[];
#endif

#define SPLASH_FONT_W              8
#define SPLASH_FONT_H              16
#define SPLASH_TEXT_BOTTOM_MARGIN  80
#define SPLASH_BIOS_BAR_BOTTOM_OFF 62
#define SPLASH_BIOS_BAND_PAD_TOP   30
#define SPLASH_BIOS_BAND_TOP_OFF   (SPLASH_BIOS_BAR_BOTTOM_OFF + SPLASH_BIOS_BAND_PAD_TOP)
#define SPLASH_BIOS_TEXT_GAP       12
#define SPLASH_TEXT_COLOR_565      ((uint16_t)(((180U >> 3) << 11) | ((180U >> 2) << 5) | (180U >> 3)))
#define SPLASH_MAX_USER_FILE_BYTES (8U * 1024U * 1024U)
#define SPLASH_STATIC_HOLD_MS      1200U

/* Embedded 8x16 Consolas-derived bitmap font (ASCII 32..126), matching fb-splash.c */
static const uint8_t s_font_8x16[95][16] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x18, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x2C, 0x24, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x24, 0x24, 0x7E, 0x24, 0x24, 0xFE, 0x28, 0x28, 0x28, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x08, 0x3C, 0x68, 0x48, 0x70, 0x18, 0x16, 0x12, 0x16, 0x7C, 0x10, 0x10, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x62, 0x96, 0x94, 0x68, 0x08, 0x10, 0x2E, 0x2A, 0x4A, 0xCE, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x38, 0x6C, 0x4C, 0x68, 0x30, 0x72, 0x4A, 0xCE, 0x4E, 0x7A, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x18, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x04, 0x08, 0x10, 0x10, 0x30, 0x20, 0x20, 0x20, 0x30, 0x10, 0x18, 0x08, 0x04, 0x00, 0x00 },
    { 0x00, 0x20, 0x30, 0x10, 0x08, 0x08, 0x0C, 0x0C, 0x0C, 0x08, 0x08, 0x18, 0x30, 0x20, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x10, 0x54, 0x38, 0x38, 0x54, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x10, 0x10, 0x10, 0x7E, 0x10, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x04, 0x04, 0x0C, 0x08, 0x08, 0x10, 0x10, 0x20, 0x20, 0x60, 0x40, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x3C, 0x64, 0x46, 0x46, 0x5A, 0x62, 0x42, 0x64, 0x38, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x38, 0x48, 0x08, 0x08, 0x08, 0x08, 0x08, 0x7E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x38, 0x44, 0x04, 0x04, 0x0C, 0x18, 0x10, 0x20, 0x7E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x78, 0x04, 0x04, 0x04, 0x38, 0x04, 0x06, 0x04, 0x78, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x0C, 0x1C, 0x14, 0x24, 0x44, 0x44, 0xFE, 0x04, 0x04, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7C, 0x40, 0x40, 0x40, 0x7C, 0x04, 0x06, 0x04, 0x78, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x1C, 0x20, 0x40, 0x5C, 0x66, 0x42, 0x42, 0x66, 0x3C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7E, 0x06, 0x04, 0x0C, 0x08, 0x18, 0x10, 0x30, 0x20, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x3C, 0x66, 0x46, 0x64, 0x38, 0x64, 0x42, 0x46, 0x3C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x38, 0x64, 0x46, 0x42, 0x46, 0x3E, 0x04, 0x0C, 0x78, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x00, 0x00, 0x18, 0x18, 0x18, 0x30, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x04, 0x08, 0x10, 0x20, 0x20, 0x10, 0x08, 0x04, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x7E, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x20, 0x30, 0x18, 0x04, 0x04, 0x18, 0x30, 0x20, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x30, 0x0C, 0x04, 0x04, 0x04, 0x18, 0x10, 0x00, 0x10, 0x10, 0x00, 0x00, 0x00 },
    { 0x00, 0x1C, 0x22, 0x42, 0x42, 0x9D, 0xB5, 0xA9, 0xAA, 0xAA, 0xB6, 0xC0, 0x44, 0x38, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x18, 0x2C, 0x24, 0x24, 0x44, 0x7E, 0x42, 0x82, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7C, 0x44, 0x46, 0x44, 0x7C, 0x46, 0x42, 0x46, 0x7C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x1C, 0x22, 0x40, 0x40, 0x40, 0x40, 0x40, 0x62, 0x3C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x78, 0x44, 0x42, 0x42, 0x42, 0x42, 0x46, 0x44, 0x78, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7C, 0x60, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x7C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7C, 0x60, 0x60, 0x60, 0x7C, 0x60, 0x60, 0x60, 0x60, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x1C, 0x62, 0x40, 0x40, 0xCE, 0x42, 0x42, 0x62, 0x3E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x42, 0x42, 0x42, 0x42, 0x7E, 0x42, 0x42, 0x42, 0x42, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7E, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x7E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x4C, 0x38, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x46, 0x44, 0x48, 0x50, 0x70, 0x50, 0x48, 0x4C, 0x46, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x46, 0x66, 0x62, 0x4A, 0x5A, 0xD2, 0xC2, 0xC2, 0x82, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x62, 0x62, 0x42, 0x52, 0x52, 0x4A, 0x4A, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x3C, 0x66, 0x42, 0xC2, 0xC2, 0xC2, 0x42, 0x66, 0x3C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7C, 0x46, 0x42, 0x42, 0x44, 0x78, 0x40, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x3C, 0x66, 0x42, 0xC2, 0xC2, 0xC2, 0x42, 0x66, 0x3C, 0x18, 0x0E, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x78, 0x44, 0x44, 0x44, 0x78, 0x48, 0x44, 0x44, 0x42, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x3C, 0x60, 0x40, 0x60, 0x18, 0x04, 0x06, 0x06, 0x78, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7E, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x42, 0x64, 0x3C, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0xC2, 0x42, 0x42, 0x64, 0x24, 0x24, 0x28, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x82, 0xC2, 0xC2, 0x52, 0x5A, 0x4A, 0x6A, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x42, 0x64, 0x2C, 0x18, 0x18, 0x38, 0x2C, 0x66, 0xC2, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0xC2, 0x42, 0x64, 0x24, 0x38, 0x18, 0x10, 0x10, 0x10, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x7E, 0x04, 0x0C, 0x08, 0x10, 0x10, 0x20, 0x60, 0x7E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x3C, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x3C, 0x00, 0x00 },
    { 0x00, 0x00, 0x40, 0x20, 0x20, 0x10, 0x10, 0x18, 0x08, 0x08, 0x04, 0x04, 0x02, 0x00, 0x00, 0x00 },
    { 0x00, 0x38, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x38, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x28, 0x24, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x20, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x3C, 0x04, 0x06, 0x3E, 0x46, 0x46, 0x3E, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x40, 0x40, 0x40, 0x5C, 0x66, 0x42, 0x42, 0x42, 0x44, 0x78, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x1C, 0x20, 0x60, 0x40, 0x40, 0x20, 0x1C, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x06, 0x06, 0x06, 0x3E, 0x66, 0x46, 0x46, 0x46, 0x4E, 0x3E, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x3C, 0x64, 0x42, 0x7E, 0x40, 0x60, 0x3E, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x0E, 0x10, 0x10, 0x10, 0x7E, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x3E, 0x64, 0x44, 0x64, 0x78, 0x40, 0x7C, 0x42, 0x46, 0x7C, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x40, 0x40, 0x40, 0x5C, 0x64, 0x46, 0x46, 0x46, 0x46, 0x46, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x18, 0x18, 0x00, 0x78, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00, 0x00, 0x00 },
    { 0x00, 0x0C, 0x0C, 0x00, 0x7C, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0C, 0x08, 0x70, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x40, 0x40, 0x40, 0x46, 0x4C, 0x78, 0x70, 0x48, 0x4C, 0x46, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x78, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x76, 0x5A, 0x52, 0x52, 0x52, 0x52, 0x52, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x5C, 0x64, 0x46, 0x46, 0x46, 0x46, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x3C, 0x66, 0x42, 0x42, 0x42, 0x64, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x5C, 0x66, 0x42, 0x42, 0x42, 0x44, 0x78, 0x40, 0x40, 0x40, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x3E, 0x66, 0x46, 0x46, 0x46, 0x6E, 0x3E, 0x06, 0x06, 0x06, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x4C, 0x76, 0x62, 0x60, 0x60, 0x60, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x3C, 0x60, 0x60, 0x38, 0x04, 0x04, 0x7C, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x30, 0x30, 0xFE, 0x30, 0x30, 0x30, 0x30, 0x10, 0x1E, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x46, 0x46, 0x46, 0x46, 0x46, 0x66, 0x3E, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x42, 0x46, 0x64, 0x24, 0x28, 0x18, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x82, 0xC2, 0x52, 0x5A, 0x4A, 0x66, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x46, 0x24, 0x38, 0x18, 0x38, 0x24, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x42, 0x46, 0x64, 0x24, 0x28, 0x18, 0x18, 0x10, 0x30, 0xE0, 0x00, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x7C, 0x04, 0x08, 0x10, 0x10, 0x20, 0x7E, 0x00, 0x00, 0x00, 0x00, 0x00 },
    { 0x00, 0x0C, 0x18, 0x10, 0x10, 0x10, 0x10, 0x60, 0x10, 0x10, 0x10, 0x10, 0x18, 0x0C, 0x00, 0x00 },
    { 0x00, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x00 },
    { 0x00, 0x30, 0x10, 0x08, 0x08, 0x08, 0x08, 0x0E, 0x08, 0x08, 0x08, 0x08, 0x18, 0x30, 0x00, 0x00 },
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x72, 0x5A, 0xCC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 },
};

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

bool boot_splash_parse_header(const uint8_t *buf, size_t len, boot_splash_header_t *out)
{
    if (!buf || !out || len < 4U) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    if (len >= 12U && buf[0] == 'E' && buf[1] == 'S' && buf[2] == 'P' && buf[3] == 'L') {
        uint16_t w = rd_le16(buf + 4);
        uint16_t h = rd_le16(buf + 6);
        uint16_t nframes = rd_le16(buf + 8);
        uint16_t delay_ms = rd_le16(buf + 10);
        if (w == 0U || h == 0U || w > 4096U || h > 4096U ||
            nframes == 0U || nframes > 1000U || delay_ms == 0U) {
            return false;
        }
        uint64_t frame_bytes = (uint64_t)w * (uint64_t)h * 2ULL;
        uint64_t total_bytes = 12ULL + frame_bytes * (uint64_t)nframes;
        if (total_bytes > (uint64_t)len) {
            return false;
        }
        out->is_animated = true;
        out->width = w;
        out->height = h;
        out->frame_count = nframes;
        out->delay_ms = delay_ms;
        out->data_offset = 12U;
        out->frame_bytes = (size_t)frame_bytes;
        return true;
    }

    uint16_t w = rd_le16(buf + 0);
    uint16_t h = rd_le16(buf + 2);
    if (w == 0U || h == 0U || w > 4096U || h > 4096U) {
        return false;
    }
    uint64_t frame_bytes = (uint64_t)w * (uint64_t)h * 2ULL;
    if (4ULL + frame_bytes > (uint64_t)len) {
        return false;
    }
    out->is_animated = false;
    out->width = w;
    out->height = h;
    out->frame_count = 1U;
    out->delay_ms = SPLASH_STATIC_HOLD_MS;
    out->data_offset = 4U;
    out->frame_bytes = (size_t)frame_bytes;
    return true;
}

static uint16_t rgb565_avg2(uint16_t a, uint16_t b)
{
    uint32_t r = (((a >> 11) & 0x1FU) + ((b >> 11) & 0x1FU) + 1U) >> 1;
    uint32_t g = (((a >> 5) & 0x3FU) + ((b >> 5) & 0x3FU) + 1U) >> 1;
    uint32_t bl = ((a & 0x1FU) + (b & 0x1FU) + 1U) >> 1;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

static void blit_rgb565_centered_2x(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                    const uint16_t *img, uint32_t img_w, uint32_t img_h)
{
    uint32_t dw = img_w * 2U;
    uint32_t dh = img_h * 2U;
    uint32_t off_x = (fb_w > dw) ? ((fb_w - dw) / 2U) : 0U;
    uint32_t off_y = (fb_h > dh) ? ((fb_h - dh) / 2U) : 0U;
    for (uint32_t y = 0; y < img_h; y++) {
        uint32_t ny = (y + 1U < img_h) ? (y + 1U) : y;
        const uint16_t *r0 = img + y * img_w;
        const uint16_t *r1 = img + ny * img_w;
        uint16_t *d0 = fb + (off_y + y * 2U) * fb_w + off_x;
        uint16_t *d1 = fb + (off_y + y * 2U + 1U) * fb_w + off_x;
        for (uint32_t x = 0; x < img_w; x++) {
            uint32_t nx = (x + 1U < img_w) ? (x + 1U) : x;
            uint16_t c00 = r0[x];
            uint16_t c10 = r0[nx];
            uint16_t c01 = r1[x];
            uint16_t c11 = r1[nx];
            uint16_t h0 = rgb565_avg2(c00, c10);
            uint16_t v0 = rgb565_avg2(c00, c01);
            uint16_t hv = rgb565_avg2(h0, rgb565_avg2(c01, c11));
            d0[x * 2U]      = c00;
            d0[x * 2U + 1U] = h0;
            d1[x * 2U]      = v0;
            d1[x * 2U + 1U] = hv;
        }
    }
}

void boot_splash_blit_rgb565_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                      const uint16_t *img, uint32_t img_w, uint32_t img_h)
{
    if (!fb || !img || fb_w == 0U || fb_h == 0U || img_w == 0U || img_h == 0U) {
        return;
    }
    if (fb_w >= 640U && fb_h >= 1000U && img_w * 2U <= fb_w && img_h * 2U <= fb_h) {
        blit_rgb565_centered_2x(fb, fb_w, fb_h, img, img_w, img_h);
        return;
    }
    uint32_t off_x = (fb_w > img_w) ? ((fb_w - img_w) / 2U) : 0U;
    uint32_t off_y = (fb_h > img_h) ? ((fb_h - img_h) / 2U) : 0U;
    uint32_t sx = (img_w > fb_w) ? ((img_w - fb_w) / 2U) : 0U;
    uint32_t sy = (img_h > fb_h) ? ((img_h - fb_h) / 2U) : 0U;
    uint32_t cw = (img_w < fb_w) ? img_w : fb_w;
    uint32_t ch = (img_h < fb_h) ? img_h : fb_h;

    for (uint32_t y = 0; y < ch; y++) {
        memcpy(fb + (off_y + y) * fb_w + off_x,
               img + (sy + y) * img_w + sx,
               cw * sizeof(uint16_t));
    }
}

static int splash_scale(uint32_t fb_w, uint32_t fb_h)
{
    return (fb_w >= 640U && fb_h >= 1000U) ? 2 : 1;
}

static void draw_char_565_scaled(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                  int cx, int cy, char ch, uint16_t color565, int sc)
{
    if (ch < 32 || ch > 126) {
        ch = ' ';
    }
    if (sc < 1) sc = 1;
    const uint8_t *glyph = s_font_8x16[ch - 32];
    for (int row = 0; row < SPLASH_FONT_H; row++) {
        uint8_t bits = glyph[row];
        if (!bits) {
            continue;
        }
        for (int col = 0; col < SPLASH_FONT_W; col++) {
            if (!(bits & (1U << (7 - col)))) {
                continue;
            }
            for (int sy = 0; sy < sc; sy++) {
                int py = cy + row * sc + sy;
                if (py < 0 || py >= (int)fb_h) {
                    continue;
                }
                for (int sx = 0; sx < sc; sx++) {
                    int px = cx + col * sc + sx;
                    if (px >= 0 && px < (int)fb_w) {
                        fb[(uint32_t)py * fb_w + (uint32_t)px] = color565;
                    }
                }
            }
        }
    }
}

void boot_splash_draw_text_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                    int cy, const char *text, uint16_t color565)
{
    if (!fb || !text || !text[0] || fb_w == 0U || fb_h == 0U) {
        return;
    }
    int sc = splash_scale(fb_w, fb_h);
    int char_w = SPLASH_FONT_W * sc;
    int len = (int)strlen(text);
    int first_px = len * char_w;
    int last_px = 0;
    for (int i = 0; i < len; i++) {
        char ch = text[i];
        if (ch < 32 || ch > 126) {
            ch = ' ';
        }
        const uint8_t *glyph = s_font_8x16[ch - 32];
        for (int row = 0; row < SPLASH_FONT_H; row++) {
            uint8_t bits = glyph[row];
            if (!bits) {
                continue;
            }
            for (int col = 0; col < SPLASH_FONT_W; col++) {
                if (bits & (1U << (7 - col))) {
                    int px0 = i * char_w + col * sc;
                    int px1 = px0 + sc - 1;
                    if (px0 < first_px) first_px = px0;
                    if (px1 > last_px) last_px = px1;
                }
            }
        }
    }
    if (last_px < first_px) {
        return;
    }
    int visual_w = last_px - first_px + 1;
    int sx = ((int)fb_w - visual_w) / 2 - first_px;
    for (int i = 0; i < len; i++) {
        draw_char_565_scaled(fb, fb_w, fb_h, sx + i * char_w, cy, text[i], color565, sc);
    }
}

static void draw_text_left(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                           int x, int y, const char *text, uint16_t color565)
{
    if (!fb || !text) return;
    int sc = splash_scale(fb_w, fb_h);
    int char_w = SPLASH_FONT_W * sc;
    for (int i = 0; text[i]; i++) {
        draw_char_565_scaled(fb, fb_w, fb_h, x + i * char_w, y, text[i], color565, sc);
    }
}

static void fill_rect_565(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                          int x0, int y0, int w, int h, uint16_t color565)
{
    if (!fb || w <= 0 || h <= 0) return;
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 + w > (int)fb_w) w = (int)fb_w - x0;
    if (y0 + h > (int)fb_h) h = (int)fb_h - y0;
    for (int y = y0; y < y0 + h; y++) {
        uint16_t *row = fb + (uint32_t)y * fb_w + (uint32_t)x0;
        for (int x = 0; x < w; x++) {
            row[x] = color565;
        }
    }
}

int boot_splash_logo_text_y(uint32_t fb_w, uint32_t fb_h, uint8_t boot_style)
{
    int sc = splash_scale(fb_w, fb_h);
    int text_h = SPLASH_FONT_H * sc;
    int y;
    if (boot_style == 1U) {
        /* Place splash.txt centered above the BIOS bottom chrome band so
         * subsequent boot_splash_update_progress() redraws never overwrite it. */
        int band_top = (int)fb_h - SPLASH_BIOS_BAND_TOP_OFF * sc;
        y = band_top - text_h - SPLASH_BIOS_TEXT_GAP * sc;
    } else {
        y = (int)fb_h - SPLASH_TEXT_BOTTOM_MARGIN * sc;
    }
    if (y + text_h > (int)fb_h) {
        y = (int)fb_h - text_h;
    }
    if (y < 0) {
        y = 0;
    }
    return y;
}

#ifndef EPASS_HOST_TEST
static bool splash_json_get_str(const char *json, const char *key, char *out, size_t out_sz)
{
    if (!json || !key || !out || out_sz == 0U) return false;
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return false;
    p++;
    size_t n = 0U;
    while (*p && *p != '"' && n + 1U < out_sz) {
        if (*p == '\\' && p[1]) {
            p++;
        }
        out[n++] = *p++;
    }
    if (*p != '"') return false;
    out[n] = '\0';
    return n > 0U;
}

static bool splash_json_get_rgb565(const char *json, const char *key, uint16_t *out565)
{
    char val[16];
    if (!splash_json_get_str(json, key, val, sizeof(val))) return false;
    const char *s = val;
    if (s[0] == '#') s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (strlen(s) != 6U) return false;
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 16);
    if (!endp || *endp != '\0') return false;
    uint32_t r = (v >> 16) & 0xFFU;
    uint32_t g = (v >> 8)  & 0xFFU;
    uint32_t b = v & 0xFFU;
    if (out565) {
        *out565 = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    }
    return true;
}
#endif

static void get_active_splash_palette(uint16_t *bg, uint16_t *accent, uint16_t *text, const char **tag)
{
#ifndef EPASS_HOST_TEST
    static char s_splash_tag_buf[48];
    syscfg_data_t *cfg = vfs_get_syscfg();
    syscfg_theme_splash_colors(1U, bg, accent, text, tag);

    const char *tid = syscfg_get_active_theme(cfg);
    if (tid && tid[0]) {
        char paths[2][96];
        snprintf(paths[0], sizeof(paths[0]), "1:/themes/%s/theme.json", tid);
        snprintf(paths[1], sizeof(paths[1]), "0:/themes/%s/theme.json", tid);
        for (int i = 0; i < 2; i++) {
            FIL fil;
            if (f_open(&fil, paths[i], FA_READ) != FR_OK) continue;
            FSIZE_t fsz = f_size(&fil);
            if (fsz > 0U && fsz <= 8192U) {
                char *buf = (char *)malloc((size_t)fsz + 1U);
                if (buf) {
                    UINT br = 0;
                    FRESULT fr = f_read(&fil, buf, (UINT)fsz, &br);
                    if (fr == FR_OK && br == (UINT)fsz) {
                        buf[br] = '\0';
                        if (bg)     (void)splash_json_get_rgb565(buf, "splash_bg", bg);
                        if (accent) (void)splash_json_get_rgb565(buf, "splash_accent", accent);
                        if (text)   (void)splash_json_get_rgb565(buf, "splash_text", text);
                        if (tag && splash_json_get_str(buf, "code_tag", s_splash_tag_buf, sizeof(s_splash_tag_buf))) {
                            *tag = s_splash_tag_buf;
                        }
                    }
                    free(buf);
                }
            }
            f_close(&fil);
            break;
        }
    }
#else
    if (bg)     *bg     = 0x0862U;
    if (accent) *accent = 0x257CU;
    if (text)   *text   = 0xEF7EU;
    if (tag)    *tag    = "PRTS // TERMINAL";
#endif
}

/* Style 2: srgnboot-inspired BIOS text header + 4-stage theme-matched progress bar */
void boot_splash_draw_bios_chrome(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                  uint32_t stage, uint32_t max_stage,
                                  const char *hw_line, const char *status_text)
{
    if (!fb || fb_w < 160U || fb_h < 200U) {
        return;
    }
    if (max_stage == 0U) max_stage = 4U;
    if (stage > max_stage) stage = max_stage;

    const int sc = splash_scale(fb_w, fb_h);
    const int pad = (sc > 1) ? 28 : 16;
    uint16_t col_bg = 0x0000U, col_accent = 0x1E9FU, col_text = 0xFFFFU;
    const char *theme_tag = "PRTS // TERMINAL";
    get_active_splash_palette(&col_bg, &col_accent, &col_text, &theme_tag);
    bool is_light = (col_bg > 0x8000U);
    const uint16_t col_dim   = is_light ? 0x5AA9U : 0x9CD3U;
    const uint16_t col_barbg = is_light ? 0xD657U : 0x2124U;

    /* Top srgnboot BIOS header */
    const int hdr_h = 96 * sc;
    fill_rect_565(fb, fb_w, fb_h, 0, 0, (int)fb_w, hdr_h, col_bg);
    draw_text_left(fb, fb_w, fb_h, pad, 16 * sc, "ARKEPASS SRGNBOOT // RTOS", col_accent);
    fill_rect_565(fb, fb_w, fb_h, pad, 36 * sc, (int)fb_w - 2 * pad, 2 * sc, col_accent);
    draw_text_left(fb, fb_w, fb_h, pad, 44 * sc,
                   (hw_line && hw_line[0]) ? hw_line : "F1C200s 600MHz | 64MiB DDR1", col_text);
    draw_text_left(fb, fb_w, fb_h, pad, 64 * sc, "SPI-NAND 50MHz Dual-RX | FreeRTOS 11.3", col_dim);

    /* Bottom 4-stage progress bar & status caption */
    int bar_y = (int)fb_h - SPLASH_BIOS_BAR_BOTTOM_OFF * sc;
    int bar_x = 32 * sc;
    int bar_w = (int)fb_w - 64 * sc;
    int bar_h = 10 * sc;
    int band_top = bar_y - SPLASH_BIOS_BAND_PAD_TOP * sc;
    fill_rect_565(fb, fb_w, fb_h, 0, band_top, (int)fb_w, (int)fb_h - band_top, col_bg);

    /* Outer border */
    int bdr = 2 * sc;
    fill_rect_565(fb, fb_w, fb_h, bar_x - bdr, bar_y - bdr, bar_w + 2 * bdr, bar_h + 2 * bdr, col_dim);
    fill_rect_565(fb, fb_w, fb_h, bar_x, bar_y, bar_w, bar_h, col_barbg);
    int fill_w = (int)(((uint32_t)bar_w * stage) / max_stage);
    if (fill_w > 0) {
        fill_rect_565(fb, fb_w, fb_h, bar_x, bar_y, fill_w, bar_h, col_accent);
    }

    char caption[64];
    snprintf(caption, sizeof(caption), "[%lu/%lu] %s",
             (unsigned long)stage, (unsigned long)max_stage,
             (status_text && status_text[0]) ? status_text : "Booting...");
    boot_splash_draw_text_centered(fb, fb_w, fb_h, bar_y - 26 * sc, caption, col_text);
    boot_splash_draw_text_centered(fb, fb_w, fb_h, bar_y + 20 * sc, theme_tag, col_dim);
}

void blit_rgba_alpha_blend_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                    const uint8_t *rgba, uint32_t img_w, uint32_t img_h,
                                    uint16_t bg565)
{
    if (!fb || !rgba || fb_w == 0U || fb_h == 0U || img_w == 0U || img_h == 0U) {
        return;
    }
    uint32_t off_x = (fb_w > img_w) ? ((fb_w - img_w) / 2U) : 0U;
    uint32_t off_y = (fb_h > img_h) ? ((fb_h - img_h) / 2U) : 0U;
    uint32_t sx = (img_w > fb_w) ? ((img_w - fb_w) / 2U) : 0U;
    uint32_t sy = (img_h > fb_h) ? ((img_h - fb_h) / 2U) : 0U;
    uint32_t cw = (img_w < fb_w) ? img_w : fb_w;
    uint32_t ch = (img_h < fb_h) ? img_h : fb_h;

    uint32_t br5 = (bg565 >> 11) & 0x1FU;
    uint32_t bg6 = (bg565 >> 5) & 0x3FU;
    uint32_t bb5 = bg565 & 0x1FU;
    uint32_t bg_r = (br5 << 3) | (br5 >> 2);
    uint32_t bg_g = (bg6 << 2) | (bg6 >> 4);
    uint32_t bg_b = (bb5 << 3) | (bb5 >> 2);

    for (uint32_t y = 0; y < ch; y++) {
        uint16_t *dst = fb + (off_y + y) * fb_w + off_x;
        const uint8_t *src = rgba + ((sy + y) * img_w + sx) * 4U;
        for (uint32_t x = 0; x < cw; x++) {
            uint32_t a = src[3];
            if (a == 0U) {
                dst[x] = bg565;
            } else if (a == 255U) {
                dst[x] = (uint16_t)(((src[0] >> 3) << 11) | ((src[1] >> 2) << 5) | (src[2] >> 3));
            } else {
                uint32_t inv = 255U - a;
                uint32_t r = ((uint32_t)src[0] * a + bg_r * inv + 127U) / 255U;
                uint32_t g = ((uint32_t)src[1] * a + bg_g * inv + 127U) / 255U;
                uint32_t b = ((uint32_t)src[2] * a + bg_b * inv + 127U) / 255U;
                dst[x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            }
            src += 4;
        }
    }
}

#ifndef EPASS_HOST_TEST

static inline uint16_t rgba_to_rgb565(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (a != 255U) {
        r = (uint8_t)(((unsigned int)r * a) / 255U);
        g = (uint8_t)(((unsigned int)g * a) / 255U);
        b = (uint8_t)(((unsigned int)b * a) / 255U);
    }
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void blit_rgba_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                               const uint8_t *rgba, uint32_t img_w, uint32_t img_h)
{
    if (!fb || !rgba || fb_w == 0U || fb_h == 0U || img_w == 0U || img_h == 0U) {
        return;
    }
    uint32_t off_x = (fb_w > img_w) ? ((fb_w - img_w) / 2U) : 0U;
    uint32_t off_y = (fb_h > img_h) ? ((fb_h - img_h) / 2U) : 0U;
    uint32_t sx = (img_w > fb_w) ? ((img_w - fb_w) / 2U) : 0U;
    uint32_t sy = (img_h > fb_h) ? ((img_h - fb_h) / 2U) : 0U;
    uint32_t cw = (img_w < fb_w) ? img_w : fb_w;
    uint32_t ch = (img_h < fb_h) ? img_h : fb_h;

    for (uint32_t y = 0; y < ch; y++) {
        uint16_t *dst = fb + (off_y + y) * fb_w + off_x;
        const uint8_t *src = rgba + ((sy + y) * img_w + sx) * 4U;
        for (uint32_t x = 0; x < cw; x++) {
            dst[x] = rgba_to_rgb565(src[0], src[1], src[2], src[3]);
            src += 4;
        }
    }
}

static uint8_t *read_fatfs_file_alloc(const char *logical_path, size_t *out_len)
{
    char fpath[256];
    FIL fil;
    if (!vfs_resolve_path(logical_path, fpath, sizeof(fpath))) {
        return NULL;
    }
    if (f_open(&fil, fpath, FA_READ) != FR_OK) {
        return NULL;
    }
    FSIZE_t fsz = f_size(&fil);
    if (fsz == 0U || fsz > SPLASH_MAX_USER_FILE_BYTES) {
        f_close(&fil);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf) {
        f_close(&fil);
        return NULL;
    }
    UINT br = 0;
    FRESULT fr = f_read(&fil, buf, (UINT)fsz, &br);
    f_close(&fil);
    if (fr != FR_OK || br != (UINT)fsz) {
        free(buf);
        return NULL;
    }
    if (out_len) {
        *out_len = (size_t)fsz;
    }
    return buf;
}

static void read_overlay_text(char *out, size_t out_sz)
{
    snprintf(out, out_sz, "%s", BOOT_SPLASH_DEFAULT_TEXT);
    size_t len = 0;
    uint8_t *data = read_fatfs_file_alloc("/mnt/epass-data/boot-animation/splash.txt", &len);
    if (!data) {
        return;
    }
    size_t start = 0;
    if (len >= 3U && data[0] == 0xEFU && data[1] == 0xBBU && data[2] == 0xBFU) {
        start = 3U;
    }
    size_t n = 0;
    while (start + n < len && n + 1U < out_sz &&
           data[start + n] != '\r' && data[start + n] != '\n') {
        out[n] = (char)data[start + n];
        n++;
    }
    while (n > 0U && (out[n - 1U] == ' ' || out[n - 1U] == '\t')) {
        n--;
    }
    out[n] = '\0';
    free(data);
    if (out[0] == '\0') {
        snprintf(out, out_sz, "%s", BOOT_SPLASH_DEFAULT_TEXT);
    }
}

static void present_frame(uint16_t *rgb565_fb, const uint16_t *stage, size_t fb_bytes)
{
    (void)bsp_disp_wait_vsync(25U);
    memcpy(rgb565_fb, stage, fb_bytes);
}

static void sleep_ms_rtos(uint32_t ms)
{
    if (ms == 0U) {
        return;
    }
    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    } else {
        bsp_mdelay(ms);
    }
}

static void format_bios_hw_line(char *out, size_t sz)
{
    const plat_soc_info_t *soc = plat_soc_get_info();
    const char *soc_short = (soc && soc->soc_id == EPASS_SOC_SUNIV_F1C100S) ? "F1C100s" : "F1C200s";
    unsigned dram_mb = (soc && soc->dram_mib >= 32U) ? (unsigned)soc->dram_mib : 64U;
    uint32_t mhz = bsp_ccu_get_cpu_hz() / 1000000UL;
    const spinand_info_t *ni = bsp_spinand_get_info();
    uint32_t up_ms = (uint32_t)(bsp_timer_get_us64() / 1000ULL);
    snprintf(out, sz, "%s %luMHz | %uMB | %s | +%lums",
             soc_short, (unsigned long)mhz, dram_mb,
             ni ? ni->name : "NAND", (unsigned long)up_ms);
}

static bool try_load_png_logo(const char *logical_path, uint8_t **out_rgba,
                              uint32_t *out_w, uint32_t *out_h)
{
    size_t png_len = 0;
    uint8_t *png_buf = read_fatfs_file_alloc(logical_path, &png_len);
    if (!png_buf || png_len == 0U) {
        free(png_buf);
        return false;
    }
    int lw = 0, lh = 0, comp = 0;
    uint8_t *rgba = stbi_load_from_memory(png_buf, (int)png_len, &lw, &lh, &comp, 4);
    free(png_buf);
    if (!rgba || lw <= 0 || lh <= 0) {
        if (rgba) stbi_image_free(rgba);
        return false;
    }
    *out_rgba = rgba;
    *out_w = (uint32_t)lw;
    *out_h = (uint32_t)lh;
    return true;
}

static bool show_logo_internal(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                               uint8_t boot_style, uint32_t bios_stage, const char *status_text)
{
    if (!rgb565_fb || fb_w == 0U || fb_h == 0U) {
        return false;
    }

    char overlay_text[128];
    read_overlay_text(overlay_text, sizeof(overlay_text));
    int text_y = boot_splash_logo_text_y(fb_w, fb_h, boot_style);

    uint16_t th_bg = 0x0000U, th_accent = 0x1E9FU, th_text = SPLASH_TEXT_COLOR_565;
    get_active_splash_palette(&th_bg, &th_accent, &th_text, NULL);

    /* Priority:
     * 1) User override (/mnt/epass-data/boot-animation/logo.png or /sd/boot-animation/logo.png)
     * 2) Active theme official logo (/mnt/epass-data/themes/<tid>/boot_logo.png or /sd/themes/<tid>/boot_logo.png)
     * 3) Built-in blob_boot_logo_zlib */
    syscfg_data_t *cfg = vfs_get_syscfg();
    const char *tid = syscfg_get_active_theme(cfg);
    char cand_paths[4][96];
    snprintf(cand_paths[0], sizeof(cand_paths[0]), "/mnt/epass-data/boot-animation/logo.png");
    snprintf(cand_paths[1], sizeof(cand_paths[1]), "/sd/boot-animation/logo.png");
    snprintf(cand_paths[2], sizeof(cand_paths[2]), "/mnt/epass-data/themes/%s/boot_logo.png", tid);
    snprintf(cand_paths[3], sizeof(cand_paths[3]), "/sd/themes/%s/boot_logo.png", tid);

    uint8_t *png_rgba = NULL;
    uint32_t logo_w = 0U, logo_h = 0U;
    const char *logo_src = "builtin";
    for (int i = 0; i < 4; i++) {
        if (try_load_png_logo(cand_paths[i], &png_rgba, &logo_w, &logo_h)) {
            logo_src = cand_paths[i];
            break;
        }
    }

    char *raw = NULL;
    boot_splash_header_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    if (!png_rgba) {
        size_t zlen = (size_t)(blob_boot_logo_zlib_end - blob_boot_logo_zlib_start);
        int raw_len = 0;
        raw = stbi_zlib_decode_malloc_guesssize(
            (const char *)blob_boot_logo_zlib_start, (int)zlen,
            (int)BOOT_LOGO_RAW_SIZE, &raw_len);
        if (!raw || raw_len <= 0 ||
            !boot_splash_parse_header((const uint8_t *)raw, (size_t)raw_len, &hdr)) {
            free(raw);
            return false;
        }
        logo_w = hdr.width;
        logo_h = hdr.height;
    }

    size_t fb_bytes = (size_t)fb_w * (size_t)fb_h * sizeof(uint16_t);
    uint16_t *stage_fb = (uint16_t *)malloc(fb_bytes);
    uint16_t *target = stage_fb ? stage_fb : rgb565_fb;
    uint32_t total_px = fb_w * fb_h;
    for (uint32_t i = 0; i < total_px; i++) {
        target[i] = th_bg;
    }

    if (png_rgba) {
        blit_rgba_alpha_blend_centered(target, fb_w, fb_h, png_rgba, logo_w, logo_h, th_bg);
        stbi_image_free(png_rgba);
    } else {
        boot_splash_blit_rgb565_centered(target, fb_w, fb_h,
                                         (const uint16_t *)(raw + hdr.data_offset),
                                         hdr.width, hdr.height);
    }
    if (boot_style == 0U) {
        int sc = splash_scale(fb_w, fb_h);
        fill_rect_565(target, fb_w, fb_h, 0, 0, (int)fb_w, 3 * sc, th_accent);
        fill_rect_565(target, fb_w, fb_h, 0, (int)fb_h - 3 * sc, (int)fb_w, 3 * sc, th_accent);
    }
    if (overlay_text[0]) {
        boot_splash_draw_text_centered(target, fb_w, fb_h, text_y,
                                       overlay_text, th_text);
    }
    if (boot_style == 1U) {
        char hw[64];
        format_bios_hw_line(hw, sizeof(hw));
        boot_splash_draw_bios_chrome(target, fb_w, fb_h, bios_stage, 4U, hw, status_text);
    }

    if (stage_fb) {
        present_frame(rgb565_fb, stage_fb, fb_bytes);
        free(stage_fb);
    }
    free(raw);

    if (boot_style == 1U) {
        printf("[splash] Boot logo displayed (%s, %ux%u, style=1 BIOS stage=%lu '%s', text='%s' y=%d)\n",
               logo_src, (unsigned)logo_w, (unsigned)logo_h, (unsigned long)bios_stage,
               status_text ? status_text : "", overlay_text, text_y);
    } else {
        printf("[splash] Boot logo displayed (%s, %ux%u, text='%s' y=%d)\n",
               logo_src, (unsigned)logo_w, (unsigned)logo_h, overlay_text, text_y);
    }
    return true;
}

bool boot_splash_show_logo(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h)
{
    return show_logo_internal(rgb565_fb, fb_w, fb_h, 0U, 0U, NULL);
}

bool boot_splash_show_logo_styled(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                  uint8_t boot_style, uint32_t stage, const char *status_text)
{
    return show_logo_internal(rgb565_fb, fb_w, fb_h, boot_style, stage, status_text);
}

void boot_splash_update_progress(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                 uint32_t stage, const char *status_text)
{
    if (!rgb565_fb) return;
    char hw[64];
    format_bios_hw_line(hw, sizeof(hw));
    boot_splash_draw_bios_chrome(rgb565_fb, fb_w, fb_h, stage, 4U, hw, status_text);
}

void boot_splash_alpha_fade_out(int layer, uint32_t frames)
{
    if (frames == 0U) frames = 18U;
    for (uint32_t i = 1U; i <= frames; i++) {
        uint8_t alpha = (uint8_t)((255U * (frames - i)) / frames);
        bsp_disp_layer_set_alpha(layer, alpha);
        bsp_disp_commit();
        if (!bsp_disp_wait_vsync(25U)) {
            sleep_ms_rtos(14U);
        }
    }
}

static bool play_espl_buffer(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                             const uint8_t *buf, size_t len,
                             const char *overlay_text, uint32_t default_loops,
                             const char *src_tag)
{
    boot_splash_header_t hdr;
    if (!boot_splash_parse_header(buf, len, &hdr)) {
        return false;
    }

    size_t fb_bytes = (size_t)fb_w * (size_t)fb_h * sizeof(uint16_t);
    uint16_t *stage = (uint16_t *)malloc(fb_bytes);
    if (!stage) {
        return false;
    }

    int text_y = boot_splash_logo_text_y(fb_w, fb_h, 0U);
    uint32_t loops = 1U;
    if (hdr.is_animated) {
        loops = (hdr.frame_count >= 40U) ? 1U : (default_loops ? default_loops : 1U);
    }

    printf("[splash] Playing %s (%s %ux%u frames=%u delay=%ums loops=%lu text='%s')\n",
           src_tag, hdr.is_animated ? "ESPL" : "static",
           hdr.width, hdr.height, hdr.frame_count, hdr.delay_ms,
           (unsigned long)loops, overlay_text ? overlay_text : "");

    for (uint32_t lp = 0; lp < loops; lp++) {
        for (uint16_t fi = 0; fi < hdr.frame_count; fi++) {
            uint64_t t0 = bsp_timer_get_us64();
            const uint16_t *fpx = (const uint16_t *)(buf + hdr.data_offset + (size_t)fi * hdr.frame_bytes);
            memset(stage, 0, fb_bytes);
            boot_splash_blit_rgb565_centered(stage, fb_w, fb_h, fpx, hdr.width, hdr.height);
            if (overlay_text && overlay_text[0]) {
                boot_splash_draw_text_centered(stage, fb_w, fb_h, text_y,
                                               overlay_text, SPLASH_TEXT_COLOR_565);
            }
            present_frame(rgb565_fb, stage, fb_bytes);
            uint32_t elapsed_ms = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
            if (hdr.delay_ms > elapsed_ms) {
                sleep_ms_rtos(hdr.delay_ms - elapsed_ms);
            }
        }
    }

    free(stage);
    return true;
}

static bool try_play_user_gif(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                              const char *path, const char *overlay_text,
                              uint32_t default_loops)
{
    size_t len = 0;
    uint8_t *raw = read_fatfs_file_alloc(path, &len);
    if (!raw) {
        return false;
    }
    int *delays = NULL;
    int w = 0, h = 0, nframes = 0, comp = 0;
    stbi_uc *frames = stbi_load_gif_from_memory(raw, (int)len, &delays, &w, &h, &nframes, &comp, 4);
    free(raw);
    if (!frames || w <= 0 || h <= 0 || nframes <= 0) {
        if (frames) stbi_image_free(frames);
        free(delays);
        return false;
    }

    size_t fb_bytes = (size_t)fb_w * (size_t)fb_h * sizeof(uint16_t);
    uint16_t *stage = (uint16_t *)malloc(fb_bytes);
    if (!stage) {
        stbi_image_free(frames);
        free(delays);
        return false;
    }

    int text_y = boot_splash_logo_text_y(fb_w, fb_h, 0U);
    int max_f = (nframes > 100) ? 100 : nframes;
    uint32_t loops = (max_f >= 40) ? 1U : (default_loops ? default_loops : 1U);
    printf("[splash] Playing %s (GIF %dx%d frames=%d loops=%lu)\n",
           path, w, h, max_f, (unsigned long)loops);

    size_t frame_rgba_sz = (size_t)w * (size_t)h * 4U;
    for (uint32_t lp = 0; lp < loops; lp++) {
        for (int fi = 0; fi < max_f; fi++) {
            uint64_t t0 = bsp_timer_get_us64();
            memset(stage, 0, fb_bytes);
            blit_rgba_centered(stage, fb_w, fb_h, frames + (size_t)fi * frame_rgba_sz,
                               (uint32_t)w, (uint32_t)h);
            if (overlay_text && overlay_text[0]) {
                boot_splash_draw_text_centered(stage, fb_w, fb_h, text_y,
                                               overlay_text, SPLASH_TEXT_COLOR_565);
            }
            present_frame(rgb565_fb, stage, fb_bytes);
            uint32_t dms = (delays && delays[fi] >= 10) ? (uint32_t)delays[fi] : 40U;
            uint32_t elapsed_ms = (uint32_t)((bsp_timer_get_us64() - t0) / 1000ULL);
            if (dms > elapsed_ms) {
                sleep_ms_rtos(dms - elapsed_ms);
            }
        }
    }

    free(stage);
    stbi_image_free(frames);
    free(delays);
    return true;
}

static bool try_play_user_static_img(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                     const char *path, const char *overlay_text)
{
    size_t len = 0;
    uint8_t *raw = read_fatfs_file_alloc(path, &len);
    if (!raw) {
        return false;
    }
    int w = 0, h = 0, comp = 0;
    stbi_uc *rgba = stbi_load_from_memory(raw, (int)len, &w, &h, &comp, 4);
    free(raw);
    if (!rgba || w <= 0 || h <= 0) {
        if (rgba) stbi_image_free(rgba);
        return false;
    }

    size_t fb_bytes = (size_t)fb_w * (size_t)fb_h * sizeof(uint16_t);
    uint16_t *stage = (uint16_t *)calloc(1, fb_bytes);
    if (!stage) {
        stbi_image_free(rgba);
        return false;
    }
    int text_y = boot_splash_logo_text_y(fb_w, fb_h, 0U);
    blit_rgba_centered(stage, fb_w, fb_h, rgba, (uint32_t)w, (uint32_t)h);
    if (overlay_text && overlay_text[0]) {
        boot_splash_draw_text_centered(stage, fb_w, fb_h, text_y,
                                       overlay_text, SPLASH_TEXT_COLOR_565);
    }
    printf("[splash] Showing %s (%dx%d hold=%ums)\n", path, w, h, SPLASH_STATIC_HOLD_MS);
    present_frame(rgb565_fb, stage, fb_bytes);
    sleep_ms_rtos(SPLASH_STATIC_HOLD_MS);
    free(stage);
    stbi_image_free(rgba);
    return true;
}

bool boot_splash_play_animation(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                uint32_t default_loops)
{
    if (!rgb565_fb || fb_w == 0U || fb_h == 0U) {
        return false;
    }

    char overlay_text[128];
    read_overlay_text(overlay_text, sizeof(overlay_text));

    /* Priority matches epass-boot-splash-sync.sh:
     * 1. splash.splash  2. boot_anim.gif  3. boot.png  4. boot.jpg  5. built-in default ESPL */
    size_t ulen = 0;
    uint8_t *ubuf = read_fatfs_file_alloc("/mnt/epass-data/boot-animation/splash.splash", &ulen);
    if (ubuf) {
        bool ok = play_espl_buffer(rgb565_fb, fb_w, fb_h, ubuf, ulen,
                                   overlay_text, default_loops, "user splash.splash");
        free(ubuf);
        if (ok) return true;
    }
    if (try_play_user_gif(rgb565_fb, fb_w, fb_h,
                          "/mnt/epass-data/boot-animation/boot_anim.gif",
                          overlay_text, default_loops)) {
        return true;
    }
    if (try_play_user_static_img(rgb565_fb, fb_w, fb_h,
                                 "/mnt/epass-data/boot-animation/boot.png", overlay_text)) {
        return true;
    }
    if (try_play_user_static_img(rgb565_fb, fb_w, fb_h,
                                 "/mnt/epass-data/boot-animation/boot.jpg", overlay_text)) {
        return true;
    }

    /* No user custom animation in boot-animation/: skip straight to PRTS with zero extra delay */
    return false;
}

void boot_splash_ensure_readme(const char *drive_prefix)
{
    if (!drive_prefix || !drive_prefix[0]) {
        return;
    }
    char dir_path[64];
    char file_path[96];
    FILINFO fno;
    snprintf(dir_path, sizeof(dir_path), "%s/boot-animation", drive_prefix);
    (void)f_mkdir(dir_path);

    snprintf(file_path, sizeof(file_path), "%s/boot-animation/README.txt", drive_prefix);
    if (f_stat(file_path, &fno) == FR_OK) {
        return;
    }
    static const char s_readme[] =
        "=== ArkEPass Boot Animation ===\n\n"
        "Put custom boot animation files here.\n\n"
        "Priority:\n"
        "  1. splash.splash   - pre-converted ArkEPass ESPL/static splash file\n"
        "  2. boot_anim.gif   - animated GIF, decoded at boot\n"
        "  3. boot.png        - static PNG, decoded at boot\n"
        "  4. boot.jpg        - static JPEG, decoded at boot\n\n"
        "Optional:\n"
        "  splash.txt         - one-line overlay text shown near the bottom\n\n"
        "Recommended size:\n"
        "  360x640 for full screen, or 300x300 for centered animation.\n";
    FIL fil;
    if (f_open(&fil, file_path, FA_CREATE_NEW | FA_WRITE) == FR_OK) {
        UINT bw = 0;
        (void)f_write(&fil, s_readme, (UINT)(sizeof(s_readme) - 1U), &bw);
        (void)f_sync(&fil);
        (void)f_close(&fil);
    }
}
#endif
