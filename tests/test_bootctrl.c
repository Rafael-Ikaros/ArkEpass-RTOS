#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bootctrl.h"
#include "epass_fw_header.h"
#include "syscfg.h"

static void test_bootctrl_pingpong_and_rollback(void)
{
    epass_bootctrl_t a, b, cur;
    int bank = -99;

    /* 1. Both empty -> defaults to Slot A */
    memset(&a, 0xFF, sizeof(a));
    memset(&b, 0xFF, sizeof(b));
    assert(!bootctrl_select(&a, &b, &cur, &bank));
    assert(bank == -1);
    assert(cur.active_slot == 0U && cur.confirmed_slot == 0U && cur.trial_pending == 0U);

    /* 2. Prepare OTA trial into Slot B with 3 tries */
    bootctrl_prepare_trial(&cur, 1U, 3U, 0x12345678UL);
    int wbank = bootctrl_seal_next(&cur);
    assert(wbank == 1);
    b = cur;
    assert(bootctrl_select(&a, &b, &cur, &bank));
    assert(bank == 1);
    assert(cur.active_slot == 1U && cur.trial_pending == 1U && cur.tries_left == 3U);

    /* 3. Simulate 3 failed boots (never confirmed) -> 4th boot auto-rolls back to Slot A! */
    for (int attempt = 1; attempt <= 3; attempt++) {
        uint8_t slot = 99;
        bool need_w = false, rb = false;
        bootctrl_decide_boot(&cur, &slot, &need_w, &rb);
        assert(slot == 1U);
        assert(need_w == true);
        assert(rb == false);
        assert(cur.tries_left == (uint8_t)(3 - attempt));
        wbank = bootctrl_seal_next(&cur);
        if (wbank == 0) a = cur; else b = cur;
        assert(bootctrl_select(&a, &b, &cur, &bank));
        assert(bank == wbank);
    }

    /* 4th boot: tries_left == 0 -> AUTO-ROLLBACK to Slot A! */
    uint8_t slot = 99;
    bool need_w = false, rb = false;
    bootctrl_decide_boot(&cur, &slot, &need_w, &rb);
    assert(slot == 0U);
    assert(need_w == true);
    assert(rb == true);
    assert(cur.active_slot == 0U && cur.trial_pending == 0U && cur.rollback_count == 1U);

    /* 4. Simulate successful OTA trial into Slot B -> confirmed healthy */
    bootctrl_prepare_trial(&cur, 1U, 3U, 0xAABBCCDDUL);
    bootctrl_decide_boot(&cur, &slot, &need_w, &rb);
    assert(slot == 1U && !rb && cur.tries_left == 2U);
    assert(bootctrl_confirm(&cur, 1U));
    assert(cur.confirmed_slot == 1U && cur.active_slot == 1U && cur.trial_pending == 0U);
    /* Second confirm is a no-op */
    assert(!bootctrl_confirm(&cur, 1U));
}

static void test_epfw_and_epu_soc_isolation(void)
{
    /* Valid F1C200s EPFW v2 header */
    epass_fw_hdr_t h_f1c;
    memset(&h_f1c, 0, sizeof(h_f1c));
    h_f1c.magic = EPASS_FW_MAGIC;
    h_f1c.version = EPASS_FW_VERSION;
    h_f1c.payload_len = 512000U;
    h_f1c.load_addr = EPASS_FW_LOAD_ADDR;
    h_f1c.entry_addr = EPASS_FW_LOAD_ADDR;
    h_f1c.payload_crc = 0xDEADBEEFUL;
    h_f1c.soc_id = EPASS_SOC_SUNIV_F1C200S;
    strcpy(h_f1c.build_tag, "F1C200s-Test");
    h_f1c.header_crc = bootctrl_crc32(&h_f1c, sizeof(h_f1c));

    assert(epfw_header_is_valid(&h_f1c, EPASS_SOC_SUNIV_F1C200S));
    assert(epfw_header_is_valid(&h_f1c, EPASS_SOC_SUNIV_F1C100S));
    assert(epfw_header_is_valid(&h_f1c, EPASS_SOC_ANY_F1C));
    /* Must strictly reject D1s! */
    assert(!epfw_header_is_valid(&h_f1c, EPASS_SOC_SUN20I_D1S));

    /* Universal F1C (0x00166300) EPFW v2 header must match both F1C100s and F1C200s */
    epass_fw_hdr_t h_f1c_any = h_f1c;
    h_f1c_any.soc_id = EPASS_SOC_ANY_F1C;
    h_f1c_any.header_crc = 0U;
    h_f1c_any.header_crc = bootctrl_crc32(&h_f1c_any, sizeof(h_f1c_any));
    assert(epfw_header_is_valid(&h_f1c_any, EPASS_SOC_SUNIV_F1C100S));
    assert(epfw_header_is_valid(&h_f1c_any, EPASS_SOC_SUNIV_F1C200S));
    assert(!epfw_header_is_valid(&h_f1c_any, EPASS_SOC_SUN20I_D1S));

    /* D1s EPFW v2 header must be rejected on both F1C100s and F1C200s! */
    epass_fw_hdr_t h_d1s = h_f1c;
    h_d1s.soc_id = EPASS_SOC_SUN20I_D1S;
    h_d1s.header_crc = 0U;
    h_d1s.header_crc = bootctrl_crc32(&h_d1s, sizeof(h_d1s));
    assert(epfw_header_is_valid(&h_d1s, EPASS_SOC_SUN20I_D1S));
    assert(!epfw_header_is_valid(&h_d1s, EPASS_SOC_SUNIV_F1C200S));
    assert(!epfw_header_is_valid(&h_d1s, EPASS_SOC_SUNIV_F1C100S));

    /* Multi-SoC Universal EPU header containing both F1C200s and D1s */
    epass_epu_hdr_t epu;
    memset(&epu, 0, sizeof(epu));
    epu.magic = EPASS_EPU_MAGIC;
    epu.version = EPASS_EPU_VERSION;
    epu.entry_count = 2U;
    strcpy(epu.release_tag, "Next-Universal-v1");
    epu.entries[0].soc_id = EPASS_SOC_SUNIV_F1C200S;
    epu.entries[0].arch_flags = 0U;
    epu.entries[0].epfw_offset = 256U;
    epu.entries[0].epfw_size = 100000U;
    epu.entries[1].soc_id = EPASS_SOC_SUN20I_D1S;
    epu.entries[1].arch_flags = 1U;
    epu.entries[1].epfw_offset = 100352U;
    epu.entries[1].epfw_size = 120000U;
    epu.header_crc = bootctrl_crc32(&epu, sizeof(epu));

    assert(epu_header_is_valid(&epu));
    const epass_epu_entry_t *e_f1c = epu_find_soc_entry(&epu, EPASS_SOC_SUNIV_F1C200S);
    const epass_epu_entry_t *e_d1s = epu_find_soc_entry(&epu, EPASS_SOC_SUN20I_D1S);
    assert(e_f1c && e_f1c->epfw_offset == 256U && e_f1c->arch_flags == 0U);
    assert(e_d1s && e_d1s->epfw_offset == 100352U && e_d1s->arch_flags == 1U);
    assert(epu_find_soc_entry(&epu, 0x00999901UL) == NULL);

    /* Boot handoff CRC verification */
    epass_boot_handoff_t ho;
    memset(&ho, 0, sizeof(ho));
    ho.booted_slot = 1U;
    ho.boot_source = EPASS_BOOT_SRC_NAND_B;
    ho.was_trial = 1U;
    ho.dram_mib = 64U;
    ho.soc_id = EPASS_SOC_SUNIV_F1C200S;
    boot_handoff_seal(&ho);
    assert(boot_handoff_is_valid(&ho));
    ho.booted_slot = 0U;
    assert(!boot_handoff_is_valid(&ho));

    /* syscfg hw_configured default & layout sanity */
    syscfg_data_t cfg;
    syscfg_defaults(&cfg);
    assert(cfg.hw_configured == 0U && cfg.onboarding_done == 0U);

    /* One-shot Standalone Bootloader request & consumption */
    epass_bootctrl_t bc;
    bootctrl_init_default(&bc);
    assert(!bootctrl_consume_bootloader_request(&bc));
    bootctrl_request_bootloader(&bc);
    (void)bootctrl_seal_next(&bc);
    assert(bootctrl_is_valid(&bc));
    assert(bootctrl_consume_bootloader_request(&bc));
    assert(!bootctrl_consume_bootloader_request(&bc));

    /* bootctrl_prepare_trial must clear stale boot_mode; OTA skip-BL-key one-shot round-trip */
    bootctrl_request_bootloader(&bc);
    bootctrl_prepare_trial(&bc, 1U, 3U, 0x55AA1234UL);
    assert(bc.boot_mode == EPASS_BOOT_MODE_NORMAL);
    assert(!bootctrl_consume_bootloader_request(&bc));
    assert(!bootctrl_consume_skip_bl_key(&bc));

    bootctrl_request_skip_bl_key(&bc);
    (void)bootctrl_seal_next(&bc);
    assert(bootctrl_is_valid(&bc));
    assert(bootctrl_consume_skip_bl_key(&bc));
    assert(!bootctrl_consume_skip_bl_key(&bc));
    assert(bc.boot_mode == EPASS_BOOT_MODE_NORMAL);

    /* RAM-assisted high-speed FEL flash job descriptor ("RFJ1") validation & layout */
    assert(sizeof(epass_ramflash_job_t) == 64U);
    assert(offsetof(epass_ramflash_job_t, theme_addr) == 32U);
    assert(offsetof(epass_ramflash_job_t, theme_size) == 36U);
    assert(offsetof(epass_ramflash_job_t, theme_crc32) == 40U);
    assert(sizeof(epass_theme_pack_hdr_t) == 48U);
    assert(sizeof(epass_theme_pack_entry_t) == 56U);

    epass_ramflash_job_t rfj;
    memset(&rfj, 0, sizeof(rfj));
    rfj.flags = EPASS_RAMFLASH_FLAG_ERASE_ALL | EPASS_RAMFLASH_FLAG_PRECONFIG | EPASS_RAMFLASH_FLAG_AUTO_REBOOT;
    rfj.epu_addr = EPASS_RAMFLASH_EPU_ADDR;
    rfj.epu_size = 5500000U;
    rfj.epu_crc32 = 0x12345678UL;
    rfj.board_rev = EPASS_BOARD_REV_0_6;
    rfj.screen_type = EPASS_SCREEN_LAOWU;
    rfj.swap_br = 1U;
    rfj.boot_mode = EPASS_RAMFLASH_BOOT_QUICK_START;
    rfj.brightness = 6U;
    rfj.theme_addr = EPASS_RAMFLASH_THEME_ADDR;
    rfj.theme_size = 2048U;
    rfj.theme_crc32 = 0xCAFEBABEUL;
    ramflash_job_seal(&rfj);
    assert(ramflash_job_is_valid(&rfj));
    rfj.boot_mode = 2U;
    assert(!ramflash_job_is_valid(&rfj));

    /* TPK1 theme pack container header & entry CRC32 verification */
    {
        const char sample_payload[] = "{\"id\":\"my_custom_01\",\"name\":\"Custom\"}";
        uint32_t plen = (uint32_t)(sizeof(sample_payload) - 1U);
        uint32_t data_off = (uint32_t)(sizeof(epass_theme_pack_hdr_t) + sizeof(epass_theme_pack_entry_t));
        uint32_t total_sz = data_off + plen;
        uint8_t blob[256];
        memset(blob, 0, sizeof(blob));
        memcpy(blob + data_off, sample_payload, plen);

        epass_theme_pack_entry_t ent;
        memset(&ent, 0, sizeof(ent));
        memcpy(ent.filename, "theme.json", 10U);
        ent.data_offset = data_off;
        ent.data_size   = plen;
        ent.data_crc32  = bootctrl_crc32(blob + data_off, plen);
        memcpy(blob + sizeof(epass_theme_pack_hdr_t), &ent, sizeof(ent));

        epass_theme_pack_hdr_t thdr;
        memset(&thdr, 0, sizeof(thdr));
        thdr.magic         = EPASS_THEME_PACK_MAGIC;
        thdr.version       = EPASS_THEME_PACK_VERSION;
        memcpy(thdr.theme_id, "my_custom_01", 12U);
        thdr.file_count    = 1U;
        thdr.total_size    = total_sz;
        thdr.payload_crc32 = bootctrl_crc32(blob + data_off, total_sz - data_off);
        thdr.header_crc32  = bootctrl_crc32(&thdr, offsetof(epass_theme_pack_hdr_t, header_crc32));
        memcpy(blob, &thdr, sizeof(thdr));

        epass_theme_pack_hdr_t rd_hdr;
        epass_theme_pack_entry_t rd_ent;
        memcpy(&rd_hdr, blob, sizeof(rd_hdr));
        memcpy(&rd_ent, blob + sizeof(rd_hdr), sizeof(rd_ent));
        assert(rd_hdr.magic == EPASS_THEME_PACK_MAGIC && rd_hdr.version == EPASS_THEME_PACK_VERSION);
        assert(rd_hdr.header_crc32 == bootctrl_crc32(&rd_hdr, offsetof(epass_theme_pack_hdr_t, header_crc32)));
        assert(rd_hdr.payload_crc32 == bootctrl_crc32(blob + data_off, rd_hdr.total_size - data_off));
        assert(rd_ent.data_crc32 == bootctrl_crc32(blob + rd_ent.data_offset, rd_ent.data_size));
        assert(strcmp(rd_hdr.theme_id, "my_custom_01") == 0);
        assert(strcmp(rd_ent.filename, "theme.json") == 0);
    }

    /* Strict A/B OTA trial confirmation health gate */
    bootctrl_trial_health_t th = {
        .uptime_ms = 5000U,
        .display_handoff_ready = true,
        .storage_mounted = true,
        .nand_format_blocked = false,
        .video_fatal_error = false,
        .video_paused_or_app_active = false,
        .video_presented_frames = 3U,
    };
    assert(bootctrl_trial_health_ready(&th));

    bootctrl_trial_health_t bad = th;
    bad.uptime_ms = 4999U;
    assert(!bootctrl_trial_health_ready(&bad));

    bad = th;
    bad.display_handoff_ready = false;
    assert(!bootctrl_trial_health_ready(&bad));

    bad = th;
    bad.storage_mounted = false;
    assert(!bootctrl_trial_health_ready(&bad));

    bad = th;
    bad.nand_format_blocked = true;
    assert(!bootctrl_trial_health_ready(&bad));

    /* Video decoding failures or 0 presented frames must NOT block OTA confirmation */
    bad = th;
    bad.video_fatal_error = true;
    bad.video_presented_frames = 0U;
    bad.video_paused_or_app_active = false;
    assert(bootctrl_trial_health_ready(&bad));
}

int main(void)
{
    test_bootctrl_pingpong_and_rollback();
    test_epfw_and_epu_soc_isolation();
    printf("test_bootctrl: ALL PASSED\n");
    return 0;
}
