#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Prepare 10 MiB RAM FAT16 rescue drive (2:) with INFO.TXT & README.TXT and start USB MSC. */
int      bl_usb_msc_start(const char *info_txt);
void     bl_usb_msc_stop(void);
bool     bl_usb_msc_is_configured(void);
uint32_t bl_usb_msc_write_sectors(void);
uint32_t bl_usb_msc_idle_ms(void);
void     bl_usb_msc_reset_write_stats(void);

/* Scan virtual rescue drive (2:/) for a valid .epu or .epfw firmware image. */
bool     bl_usb_msc_find_uploaded_image(char *out_path, uint32_t out_sz, uint32_t *out_bytes);
