#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "epass_fw_header.h"

/*
 * Shared A/B Boot Control & EPFW/EPU Validation Library
 * Freestanding C — compiled identically into SPL, FreeRTOS firmware, and host tests.
 */

uint32_t bootctrl_crc32(const void *data, size_t len);
void     bootctrl_init_default(epass_bootctrl_t *bc);
bool     bootctrl_is_valid(const epass_bootctrl_t *bc);

/* Select highest valid sequence between Bank A (0) and Bank B (1).
 * Returns true if at least one valid bank existed (sets *out_bank to 0 or 1);
 * returns false and fills default Slot A into *out if neither is valid (*out_bank = -1). */
bool     bootctrl_select(const epass_bootctrl_t *bank_a,
                         const epass_bootctrl_t *bank_b,
                         epass_bootctrl_t *out,
                         int *out_bank);

/* Decide which slot SPL should attempt to boot.
 * Updates *bc in-place (decrementing tries_left or executing auto-rollback when tries_left==0).
 * Sets *need_write_out=true if *bc must be persisted to the opposite ping-pong bank. */
void     bootctrl_decide_boot(epass_bootctrl_t *bc,
                              uint8_t *slot_out,
                              bool *need_write_out,
                              bool *rolled_back_out);

/* Prepare *bc for an OTA trial boot into target_slot (0 or 1). */
void     bootctrl_prepare_trial(epass_bootctrl_t *bc,
                                uint8_t target_slot,
                                uint8_t tries,
                                uint32_t payload_crc);

/* Confirm that booted_slot booted cleanly; clears trial_pending and sets confirmed_slot.
 * Returns true if *bc changed and needs saving. */
bool     bootctrl_confirm(epass_bootctrl_t *bc, uint8_t booted_slot);

/* Request one-shot entry into Standalone Bootloader on next reboot. */
void     bootctrl_request_bootloader(epass_bootctrl_t *bc);

/* Consume one-shot bootloader request: returns true and clears boot_mode if requested. */
bool     bootctrl_consume_bootloader_request(epass_bootctrl_t *bc);

/* Request one-shot skip of LRADC bootloader hotkey on next boot (e.g. post-FEL flash). */
void     bootctrl_request_skip_bl_key(epass_bootctrl_t *bc);

/* Consume one-shot skip-hotkey flag: returns true and clears boot_mode if set. */
bool     bootctrl_consume_skip_bl_key(epass_bootctrl_t *bc);

/* Finalize seq++ & CRC32 right before writing to bank = (bc->seq & 1). */
int      bootctrl_seal_next(epass_bootctrl_t *bc);

/* Validate EPFW v1/v2 header and optional SoC family/exact compatibility. */
bool     epfw_header_is_valid(const epass_fw_hdr_t *hdr, uint32_t expected_soc_id);

/* Validate EPU universal container header and find matching entry for expected_soc_id. */
bool     epu_header_is_valid(const epass_epu_hdr_t *hdr);
const epass_epu_entry_t *epu_find_soc_entry(const epass_epu_hdr_t *hdr, uint32_t expected_soc_id);

/* Boot handoff helpers (SPL writes @ 0x80003F00, FreeRTOS reads). */
void     boot_handoff_seal(epass_boot_handoff_t *h);
bool     boot_handoff_is_valid(const epass_boot_handoff_t *h);

/* RAM-assisted high-speed FEL flash job descriptor helpers ("RFJ1" @ 0x80F00000). */
void     ramflash_job_seal(epass_ramflash_job_t *j);
bool     ramflash_job_is_valid(const epass_ramflash_job_t *j);

/* Strict A/B OTA trial confirmation health gate (host-testable). */
typedef struct {
    uint32_t uptime_ms;
    bool     display_handoff_ready;
    bool     storage_mounted;
    bool     nand_format_blocked;
    bool     video_fatal_error;
    bool     video_paused_or_app_active;
    uint32_t video_presented_frames;
} bootctrl_trial_health_t;

bool     bootctrl_trial_health_ready(const bootctrl_trial_health_t *h);
