#include "bootctrl.h"
#include <string.h>

uint32_t bootctrl_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320UL & mask);
        }
    }
    return ~crc;
}

void bootctrl_init_default(epass_bootctrl_t *bc)
{
    memset(bc, 0, sizeof(*bc));
    bc->magic = EPASS_BOOTCTRL_MAGIC;
    bc->version = EPASS_BOOTCTRL_VERSION;
    bc->seq = 0U;
    bc->active_slot = 0U;
    bc->confirmed_slot = 0U;
    bc->trial_pending = 0U;
    bc->tries_left = 0U;
    bc->crc32 = bootctrl_crc32(bc, offsetof(epass_bootctrl_t, crc32));
}

bool bootctrl_is_valid(const epass_bootctrl_t *bc)
{
    if (!bc) return false;
    if (bc->magic != EPASS_BOOTCTRL_MAGIC || bc->version != EPASS_BOOTCTRL_VERSION) {
        return false;
    }
    if (bc->active_slot > 1U || bc->confirmed_slot > 1U) {
        return false;
    }
    uint32_t expect = bootctrl_crc32(bc, offsetof(epass_bootctrl_t, crc32));
    return bc->crc32 == expect;
}

bool bootctrl_select(const epass_bootctrl_t *bank_a,
                     const epass_bootctrl_t *bank_b,
                     epass_bootctrl_t *out,
                     int *out_bank)
{
    bool va = bootctrl_is_valid(bank_a);
    bool vb = bootctrl_is_valid(bank_b);

    if (va && vb) {
        if ((int32_t)(bank_a->seq - bank_b->seq) >= 0) {
            *out = *bank_a;
            if (out_bank) *out_bank = 0;
        } else {
            *out = *bank_b;
            if (out_bank) *out_bank = 1;
        }
        return true;
    }
    if (va) {
        *out = *bank_a;
        if (out_bank) *out_bank = 0;
        return true;
    }
    if (vb) {
        *out = *bank_b;
        if (out_bank) *out_bank = 1;
        return true;
    }

    bootctrl_init_default(out);
    if (out_bank) *out_bank = -1;
    return false;
}

void bootctrl_decide_boot(epass_bootctrl_t *bc,
                          uint8_t *slot_out,
                          bool *need_write_out,
                          bool *rolled_back_out)
{
    if (need_write_out) *need_write_out = false;
    if (rolled_back_out) *rolled_back_out = false;

    if (bc->trial_pending) {
        if (bc->tries_left > 0U) {
            bc->tries_left--;
            if (slot_out) *slot_out = bc->active_slot;
            if (need_write_out) *need_write_out = true;
        } else {
            /* Trial exhausted all boot attempts without confirming -> auto-rollback! */
            bc->active_slot = bc->confirmed_slot;
            bc->trial_pending = 0U;
            bc->tries_left = 0U;
            bc->rollback_count++;
            if (slot_out) *slot_out = bc->confirmed_slot;
            if (need_write_out) *need_write_out = true;
            if (rolled_back_out) *rolled_back_out = true;
        }
        return;
    }

    if (slot_out) *slot_out = bc->active_slot;
}

void bootctrl_prepare_trial(epass_bootctrl_t *bc,
                            uint8_t target_slot,
                            uint8_t tries,
                            uint32_t payload_crc)
{
    target_slot = (target_slot & 1U);
    if (tries == 0U) tries = EPASS_BOOTCTRL_DEFAULT_TRIES;
    bc->magic = EPASS_BOOTCTRL_MAGIC;
    bc->version = EPASS_BOOTCTRL_VERSION;
    bc->active_slot = target_slot;
    bc->trial_pending = 1U;
    bc->tries_left = tries;
    bc->boot_mode = EPASS_BOOT_MODE_NORMAL;
    if (target_slot == 0U) {
        bc->slot_a_crc = payload_crc;
    } else {
        bc->slot_b_crc = payload_crc;
    }
}

bool bootctrl_confirm(epass_bootctrl_t *bc, uint8_t booted_slot)
{
    booted_slot &= 1U;
    if (!bc->trial_pending && bc->confirmed_slot == booted_slot && bc->active_slot == booted_slot) {
        return false;
    }
    bc->active_slot = booted_slot;
    bc->confirmed_slot = booted_slot;
    bc->trial_pending = 0U;
    bc->tries_left = 0U;
    return true;
}

void bootctrl_request_bootloader(epass_bootctrl_t *bc)
{
    if (!bc) return;
    bc->magic = EPASS_BOOTCTRL_MAGIC;
    bc->version = EPASS_BOOTCTRL_VERSION;
    bc->boot_mode = EPASS_BOOT_MODE_BOOTLOADER;
}

bool bootctrl_consume_bootloader_request(epass_bootctrl_t *bc)
{
    if (!bc) return false;
    if (bc->boot_mode == EPASS_BOOT_MODE_BOOTLOADER) {
        bc->boot_mode = EPASS_BOOT_MODE_NORMAL;
        return true;
    }
    return false;
}

void bootctrl_request_skip_bl_key(epass_bootctrl_t *bc)
{
    if (!bc) return;
    bc->magic = EPASS_BOOTCTRL_MAGIC;
    bc->version = EPASS_BOOTCTRL_VERSION;
    bc->boot_mode = EPASS_BOOT_MODE_SKIP_BL_KEY;
}

bool bootctrl_consume_skip_bl_key(epass_bootctrl_t *bc)
{
    if (!bc) return false;
    if (bc->boot_mode == EPASS_BOOT_MODE_SKIP_BL_KEY) {
        bc->boot_mode = EPASS_BOOT_MODE_NORMAL;
        return true;
    }
    return false;
}

int bootctrl_seal_next(epass_bootctrl_t *bc)
{
    bc->magic = EPASS_BOOTCTRL_MAGIC;
    bc->version = EPASS_BOOTCTRL_VERSION;
    bc->seq++;
    bc->crc32 = bootctrl_crc32(bc, offsetof(epass_bootctrl_t, crc32));
    return (int)(bc->seq & 1U);
}

static bool soc_id_matches(uint32_t hdr_soc, uint32_t expected_soc)
{
    if (expected_soc == 0U) return true;
    /* Legacy v1 images have soc_id == 0 -> compatible only with suniv F1C family */
    if (hdr_soc == 0U) {
        return (expected_soc & EPASS_SOC_FAMILY_MASK) == EPASS_SOC_ANY_F1C;
    }
    if (hdr_soc == expected_soc) return true;
    /* Suniv F1C100s (32 MiB) & F1C200s (64 MiB) share one runtime-adaptive ARM926 binary;
     * any 0x001663xx image is compatible with both F1C100s and F1C200s, while strictly
     * rejecting cross-architecture chips like D1s (0x001859xx). */
    if ((hdr_soc & EPASS_SOC_FAMILY_MASK) == EPASS_SOC_ANY_F1C &&
        (expected_soc & EPASS_SOC_FAMILY_MASK) == EPASS_SOC_ANY_F1C) {
        return true;
    }
    /* Family-universal image matches any chip in the same family */
    if ((hdr_soc & ~EPASS_SOC_FAMILY_MASK) == 0U &&
        (expected_soc & EPASS_SOC_FAMILY_MASK) == hdr_soc) {
        return true;
    }
    if ((expected_soc & ~EPASS_SOC_FAMILY_MASK) == 0U &&
        (hdr_soc & EPASS_SOC_FAMILY_MASK) == expected_soc) {
        return true;
    }
    return false;
}

bool epfw_header_is_valid(const epass_fw_hdr_t *hdr, uint32_t expected_soc_id)
{
    if (!hdr) return false;
    if (hdr->magic != EPASS_FW_MAGIC) return false;
    if (hdr->version != EPASS_FW_VERSION_V1 && hdr->version != EPASS_FW_VERSION) {
        return false;
    }
    if (hdr->payload_len == 0U || hdr->payload_len > EPASS_FW_MAX_SIZE) {
        return false;
    }
    if (hdr->load_addr < 0x80000000UL || hdr->load_addr >= 0x83000000UL) {
        return false;
    }
    epass_fw_hdr_t copy = *hdr;
    copy.header_crc = 0U;
    if (bootctrl_crc32(&copy, sizeof(copy)) != hdr->header_crc) {
        return false;
    }
    return soc_id_matches(hdr->soc_id, expected_soc_id);
}

bool epu_header_is_valid(const epass_epu_hdr_t *hdr)
{
    if (!hdr) return false;
    if (hdr->magic != EPASS_EPU_MAGIC || hdr->version != EPASS_EPU_VERSION) {
        return false;
    }
    if (hdr->entry_count == 0U || hdr->entry_count > EPASS_EPU_MAX_ENTRIES) {
        return false;
    }
    epass_epu_hdr_t copy = *hdr;
    copy.header_crc = 0U;
    return bootctrl_crc32(&copy, sizeof(copy)) == hdr->header_crc;
}

const epass_epu_entry_t *epu_find_soc_entry(const epass_epu_hdr_t *hdr, uint32_t expected_soc_id)
{
    if (!epu_header_is_valid(hdr)) return NULL;
    /* Pass 1: exact match */
    for (uint32_t i = 0; i < hdr->entry_count; i++) {
        if (hdr->entries[i].soc_id == expected_soc_id && hdr->entries[i].epfw_size > 0U) {
            return &hdr->entries[i];
        }
    }
    /* Pass 2: family match (e.g. F1C200s image for F1C family) */
    for (uint32_t i = 0; i < hdr->entry_count; i++) {
        if (hdr->entries[i].epfw_size > 0U &&
            (hdr->entries[i].soc_id & EPASS_SOC_FAMILY_MASK) == (expected_soc_id & EPASS_SOC_FAMILY_MASK)) {
            return &hdr->entries[i];
        }
    }
    return NULL;
}

void boot_handoff_seal(epass_boot_handoff_t *h)
{
    h->magic = EPASS_BOOT_HANDOFF_MAGIC;
    h->version = 1U;
    h->crc32 = bootctrl_crc32(h, offsetof(epass_boot_handoff_t, crc32));
}

bool boot_handoff_is_valid(const epass_boot_handoff_t *h)
{
    if (!h) return false;
    if (h->magic != EPASS_BOOT_HANDOFF_MAGIC || h->version != 1U) {
        return false;
    }
    return bootctrl_crc32(h, offsetof(epass_boot_handoff_t, crc32)) == h->crc32;
}

void ramflash_job_seal(epass_ramflash_job_t *j)
{
    j->magic = EPASS_RAMFLASH_MAGIC;
    j->version = EPASS_RAMFLASH_VERSION;
    j->crc32 = bootctrl_crc32(j, offsetof(epass_ramflash_job_t, crc32));
}

bool ramflash_job_is_valid(const epass_ramflash_job_t *j)
{
    if (!j) return false;
    if (j->magic != EPASS_RAMFLASH_MAGIC || j->version != EPASS_RAMFLASH_VERSION) {
        return false;
    }
    if (j->epu_addr < 0x80008000UL || j->epu_size < sizeof(epass_epu_hdr_t) ||
        j->epu_size > (12U * 1024U * 1024U)) {
        return false;
    }
    return bootctrl_crc32(j, offsetof(epass_ramflash_job_t, crc32)) == j->crc32;
}

bool bootctrl_trial_health_ready(const bootctrl_trial_health_t *h)
{
    if (!h) return false;
    if (h->uptime_ms < 5000U) return false;
    if (!h->display_handoff_ready) return false;
    if (!h->storage_mounted || h->nand_format_blocked) return false;
    /* Decoupled from user video asset decoding: corrupted operator assets must not
     * block OTA confirmation or trigger silent rollback to an older firmware slot. */
    return true;
}
