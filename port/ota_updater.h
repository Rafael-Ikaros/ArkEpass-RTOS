#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bootctrl.h"
#include "epass_fw_header.h"

typedef enum {
    OTA_OK               = 0,
    OTA_ERR_INVALID_ARG  = -1,
    OTA_ERR_IO           = -2,
    OTA_ERR_BAD_FORMAT   = -3,
    OTA_ERR_SOC_MISMATCH = -4,
    OTA_ERR_CRC_MISMATCH = -5,
    OTA_ERR_TOO_LARGE    = -6,
    OTA_ERR_NAND_WRITE   = -7,
    OTA_ERR_VERIFY       = -8,
    OTA_ERR_NO_BACKUP    = -9,
} ota_err_t;

typedef struct {
    bool     is_epu;
    uint32_t soc_id;
    uint32_t epfw_offset;
    uint32_t epfw_total_size;
    uint32_t payload_len;
    uint32_t payload_crc;
    char     build_tag[32];
    char     release_tag[32];
} ota_image_info_t;

typedef struct {
    uint8_t  booted_slot;     /* 0 = A, 1 = B */
    uint8_t  active_slot;     /* bootctrl active_slot */
    uint8_t  confirmed_slot;  /* bootctrl confirmed_slot */
    uint8_t  boot_source;     /* EPASS_BOOT_SRC_* */
    bool     trial_pending;
    uint8_t  tries_left;
    bool     rolled_back;
    uint32_t rollback_count;
    uint32_t bootctrl_seq;
    uint32_t spl_load_ms;
    bool     slot_a_valid;
    bool     slot_b_valid;
    char     slot_a_tag[32];
    char     slot_b_tag[32];
} ota_status_t;

typedef void (*ota_progress_cb_t)(int percent, const char *stage, void *ctx);

/* Query active A/B boot state + probe headers of Slot A & Slot B */
int  ota_get_status(ota_status_t *out);

/* Inspect a local .epu or .epfw update file (POSIX or FatFs path) */
int  ota_inspect_file(const char *path, ota_image_info_t *out, char *err_buf, size_t err_sz);

/* Verify, flash to INACTIVE slot, readback-verify CRC32, and arm A/B trial boot */
int  ota_flash_file(const char *path, ota_progress_cb_t cb, void *cb_ctx,
                    char *err_buf, size_t err_sz);

/* Confirm currently running trial slot (clears trial_pending & tries_left) */
int  ota_confirm_current_slot(void);

/* Switch active slot back to the opposite valid slot (for manual rollback) */
int  ota_request_rollback(char *err_buf, size_t err_sz);

/* Arm one-shot entry into Standalone Bootloader (Stage 1.5) on next reboot */
int  ota_request_bootloader(void);

/* Check if current boot still needs auto-confirmation after healthy uptime */
bool ota_needs_confirm(void);
