#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ff.h"
#include "diskio.h"
#include "diskio_rtos.h"
#include "nand_dhara.h"
#include "syscfg.h"
#include "vfs_storage.h"

#define SIM_PAGE_SIZE   2048U
#define SIM_PPB         64U
#define SIM_BLOCKS      128U

typedef struct {
    uint8_t *flash;
    uint8_t *bad_map;
    bool    *page_programmed;
    uint32_t num_blocks;
    int      power_cut_countdown;
    bool     power_cut_hit;
} sim_nand_t;

static sim_nand_t s_sim;

static void sim_init_blocks(sim_nand_t *sim, uint32_t num_blocks)
{
    size_t total_pages = (size_t)num_blocks * SIM_PPB;
    sim->num_blocks = num_blocks;
    sim->flash = (uint8_t *)malloc(total_pages * SIM_PAGE_SIZE);
    sim->bad_map = (uint8_t *)calloc(num_blocks, 1);
    sim->page_programmed = (bool *)calloc(total_pages, sizeof(bool));
    assert(sim->flash && sim->bad_map && sim->page_programmed);
    memset(sim->flash, 0xFF, total_pages * SIM_PAGE_SIZE);
    if (num_blocks > 42U) {
        /* Inject two factory bad blocks */
        sim->bad_map[5] = 1;
        sim->bad_map[42] = 1;
    }
    sim->power_cut_countdown = -1;
    sim->power_cut_hit = false;
}

static void sim_init(sim_nand_t *sim)
{
    sim_init_blocks(sim, SIM_BLOCKS);
}

static void sim_free(sim_nand_t *sim)
{
    free(sim->flash);
    free(sim->bad_map);
    free(sim->page_programmed);
    memset(sim, 0, sizeof(*sim));
}

static int sim_is_bad(void *ctx, uint32_t phys_block)
{
    sim_nand_t *sim = (sim_nand_t *)ctx;
    return (phys_block < sim->num_blocks) ? sim->bad_map[phys_block] : 1;
}

static void sim_mark_bad(void *ctx, uint32_t phys_block)
{
    sim_nand_t *sim = (sim_nand_t *)ctx;
    if (phys_block < sim->num_blocks) {
        sim->bad_map[phys_block] = 1;
    }
}

static int sim_erase(void *ctx, uint32_t phys_block)
{
    sim_nand_t *sim = (sim_nand_t *)ctx;
    if (phys_block >= sim->num_blocks || sim->bad_map[phys_block]) {
        return -1;
    }
    if (sim->power_cut_countdown == 0) {
        sim->power_cut_hit = true;
        return -1;
    }
    if (sim->power_cut_countdown > 0) {
        sim->power_cut_countdown--;
    }
    uint32_t base_page = phys_block * SIM_PPB;
    memset(sim->flash + base_page * SIM_PAGE_SIZE, 0xFF, SIM_PPB * SIM_PAGE_SIZE);
    for (uint32_t i = 0; i < SIM_PPB; i++) {
        sim->page_programmed[base_page + i] = false;
    }
    return 0;
}

static int sim_prog(void *ctx, uint32_t phys_page, const uint8_t *data)
{
    sim_nand_t *sim = (sim_nand_t *)ctx;
    uint32_t block = phys_page / SIM_PPB;
    if (block >= sim->num_blocks || sim->bad_map[block]) {
        return -1;
    }
    if (sim->power_cut_countdown == 0) {
        /* Simulate torn half-written page before sudden power loss */
        memcpy(sim->flash + phys_page * SIM_PAGE_SIZE, data, SIM_PAGE_SIZE / 2);
        sim->page_programmed[phys_page] = true;
        sim->power_cut_hit = true;
        return -1;
    }
    if (sim->power_cut_countdown > 0) {
        sim->power_cut_countdown--;
    }
    /* Verify NAND rule: pages are only programmed once after erase */
    assert(!sim->page_programmed[phys_page]);
    memcpy(sim->flash + phys_page * SIM_PAGE_SIZE, data, SIM_PAGE_SIZE);
    sim->page_programmed[phys_page] = true;
    return 0;
}

static int sim_read(void *ctx, uint32_t phys_page, size_t offset, size_t len, uint8_t *data)
{
    sim_nand_t *sim = (sim_nand_t *)ctx;
    uint32_t block = phys_page / SIM_PPB;
    if (block >= sim->num_blocks || offset + len > SIM_PAGE_SIZE) {
        return -1;
    }
    memcpy(data, sim->flash + phys_page * SIM_PAGE_SIZE + offset, len);
    return 0;
}

static void test_dhara_fatfs_powerloss(void)
{
    nand_dhara_dev_t dev;
    FATFS fs;
    FIL fil;
    UINT bw = 0, br = 0;
    uint8_t work[4096];
    const char *msg1 = "ArkEPass PRTS 圣聆初雪 power-loss persistence check!\n";
    char rbuf[128] = {0};

    sim_init(&s_sim);
    nand_raw_ops_t ops = {
        .page_size = SIM_PAGE_SIZE,
        .pages_per_block = SIM_PPB,
        .start_block = 4U,
        .num_blocks = SIM_BLOCKS - 4U,
        .read_only = false,
        .is_bad = sim_is_bad,
        .mark_bad = sim_mark_bad,
        .erase = sim_erase,
        .prog = sim_prog,
        .read = sim_read,
        .ctx = &s_sim,
    };

    assert(nand_dhara_init(&dev, &ops, 4U) == 0);
    assert(!dev.resumed);
    diskio_rtos_bind_nand(&dev);

    MKFS_PARM opt = { FM_FAT | FM_SFD, 0, 0, 0, 0 };
    assert(f_mkfs("1:", &opt, work, sizeof(work)) == FR_OK);
    assert(f_mount(&fs, "1:", 1) == FR_OK);

    assert(f_mkdir("1:/圣聆初雪") == FR_OK);
    assert(f_open(&fil, "1:/圣聆初雪/info.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    assert(f_write(&fil, msg1, (UINT)strlen(msg1), &bw) == FR_OK);
    assert(bw == strlen(msg1));
    assert(f_close(&fil) == FR_OK);
    assert(f_mount(NULL, "1:", 0) == FR_OK);
    nand_dhara_deinit(&dev);

    /* Reboot #1: resume DHARA + FatFs and verify UTF-8 file */
    assert(nand_dhara_init(&dev, &ops, 4U) == 0);
    assert(dev.resumed);
    diskio_rtos_bind_nand(&dev);
    assert(f_mount(&fs, "1:", 1) == FR_OK);
    assert(f_open(&fil, "1:/圣聆初雪/info.txt", FA_READ) == FR_OK);
    assert(f_read(&fil, rbuf, sizeof(rbuf) - 1, &br) == FR_OK);
    assert(br == strlen(msg1));
    assert(strcmp(rbuf, msg1) == 0);
    assert(f_close(&fil) == FR_OK);

    /* Trigger simulated power cut during heavy uncommitted overwrite */
    s_sim.power_cut_countdown = 12;
    uint8_t junk[4096];
    memset(junk, 0xA5, sizeof(junk));
    if (f_open(&fil, "1:/volatile.bin", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        for (int i = 0; i < 64; i++) {
            if (f_write(&fil, junk, sizeof(junk), &bw) != FR_OK) {
                break;
            }
        }
        f_close(&fil);
    }
    assert(s_sim.power_cut_hit);
    s_sim.power_cut_countdown = -1;
    nand_dhara_deinit(&dev);

    /* Reboot #2 after torn write / sudden power loss: committed file must survive */
    assert(nand_dhara_init(&dev, &ops, 4U) == 0);
    assert(dev.resumed);
    diskio_rtos_bind_nand(&dev);
    assert(f_mount(&fs, "1:", 1) == FR_OK);
    memset(rbuf, 0, sizeof(rbuf));
    assert(f_open(&fil, "1:/圣聆初雪/info.txt", FA_READ) == FR_OK);
    assert(f_read(&fil, rbuf, sizeof(rbuf) - 1, &br) == FR_OK);
    assert(br == strlen(msg1));
    assert(strcmp(rbuf, msg1) == 0);
    assert(f_close(&fil) == FR_OK);
    assert(f_mount(NULL, "1:", 0) == FR_OK);

    nand_dhara_deinit(&dev);
    sim_free(&s_sim);
}

typedef struct {
    syscfg_data_t slots[2];
    bool present[2];
} mem_syscfg_t;

static int mem_cfg_read(void *ctx, int slot, void *buf, size_t len)
{
    mem_syscfg_t *m = (mem_syscfg_t *)ctx;
    if (slot < 0 || slot > 1 || !m->present[slot]) {
        return -1;
    }
    memcpy(buf, &m->slots[slot], len);
    return 0;
}

static int mem_cfg_write(void *ctx, int slot, const void *buf, size_t len)
{
    mem_syscfg_t *m = (mem_syscfg_t *)ctx;
    if (slot < 0 || slot > 1) {
        return -1;
    }
    memcpy(&m->slots[slot], buf, len);
    m->present[slot] = true;
    return 0;
}

static void test_syscfg_ab_recovery(void)
{
    mem_syscfg_t mem = {0};
    syscfg_backend_t be = { mem_cfg_read, mem_cfg_write, &mem };
    syscfg_data_t cfg;

    assert(syscfg_load(&be, &cfg) == 1); /* defaults */
    assert(cfg.onboarding_done == 0U);
    assert(strcmp(syscfg_screen_name(EPASS_SCREEN_HG4274), "hg4274") == 0);
    assert(syscfg_sanitize_screen(3U) == EPASS_SCREEN_BOE);
    assert(syscfg_sanitize_screen(4U) == EPASS_SCREEN_HSD);
    assert(syscfg_default_swap_br(EPASS_SCREEN_LAOWU) == 1U);
    assert(syscfg_default_swap_br(EPASS_SCREEN_HSD) == 0U);
    assert(syscfg_default_swap_br(EPASS_SCREEN_BOE) == 0U);
    assert(syscfg_default_swap_br(EPASS_SCREEN_HG4274) == 0U);
    assert(syscfg_default_swap_br(EPASS_SCREEN_LCD10_SSD2828) == 1U);

    /* Verify built-in PRTS default splash color profile (external themes override via theme.json) */
    uint16_t sp_bg = 0, sp_acc = 0, sp_txt = 0;
    const char *sp_tag = NULL;
    syscfg_theme_splash_colors(0U, &sp_bg, &sp_acc, &sp_txt, &sp_tag);
    assert(sp_bg < 0x2000U && strcmp(sp_tag, "PRTS // TERMINAL") == 0);
    syscfg_theme_splash_colors(1U, &sp_bg, &sp_acc, &sp_txt, &sp_tag);
    assert(sp_bg < 0x2000U && strcmp(sp_tag, "PRTS // TERMINAL") == 0);
    assert(strcmp(syscfg_get_active_theme(&cfg), "prts") == 0);
    cfg.brightness = 42;
    cfg.board_rev = EPASS_BOARD_REV_0_6;
    cfg.screen_type = EPASS_SCREEN_HG4274;
    cfg.onboarding_done = 1U;
    assert(syscfg_save(&be, &cfg) == 0); /* seq=1 -> slot 1 */

    cfg.brightness = 99;
    cfg.cpu_mhz = 528;
    assert(syscfg_save(&be, &cfg) == 0); /* seq=2 -> slot 0 */

    /* Corrupt latest slot (slot 0); loader must recover slot 1 (seq=1) */
    mem.slots[0].brightness ^= 0x55;
    syscfg_data_t loaded;
    assert(syscfg_load(&be, &loaded) == 0);
    assert(loaded.seq == 1U);
    assert(loaded.brightness == 42);
    assert(loaded.board_rev == EPASS_BOARD_REV_0_6);
    assert(loaded.screen_type == EPASS_SCREEN_HG4274);
    assert(loaded.onboarding_done == 1U);

    /* Verify Wi-Fi extension persistence + corruption fallback + legacy 72B compatibility */
    assert(SYSCFG_V1_BASE_SIZE == 72U);
    syscfg_set_wifi(&loaded, "Rhodes-2.4G", "Amiya#2026", true);
    assert(syscfg_save(&be, &loaded) == 0); /* seq=2 -> slot 0 */

    syscfg_data_t loaded_wifi;
    assert(syscfg_load(&be, &loaded_wifi) == 0);
    assert(loaded_wifi.seq == 2U);
    assert(loaded_wifi.wifi_auto_connect == 1U);
    assert(strcmp(loaded_wifi.wifi_ssid, "Rhodes-2.4G") == 0);
    assert(strcmp(loaded_wifi.wifi_pass, "Amiya#2026") == 0);
    assert(syscfg_has_wifi(&loaded_wifi));

    /* Corrupt only the Wi-Fi tail of slot 0 -> must recover slot 1 (seq=1) */
    mem.slots[0].wifi_pass[0] ^= 0x33;
    assert(syscfg_load(&be, &loaded_wifi) == 0);
    assert(loaded_wifi.seq == 1U);
    assert(!syscfg_has_wifi(&loaded_wifi));

    /* Simulate legacy 72-byte record (zero-filled Wi-Fi tail) -> must load cleanly */
    mem_syscfg_t legacy = {0};
    syscfg_data_t old_rec;
    syscfg_defaults(&old_rec);
    old_rec.seq = 5U;
    old_rec.board_rev = EPASS_BOARD_REV_B0_1;
    old_rec.screen_type = EPASS_SCREEN_LCD10_SSD2828;
    old_rec.crc32 = syscfg_crc32(&old_rec, offsetof(syscfg_data_t, crc32));
    memset((uint8_t *)&old_rec + SYSCFG_V1_BASE_SIZE, 0, sizeof(old_rec) - SYSCFG_V1_BASE_SIZE);
    legacy.slots[0] = old_rec;
    legacy.present[0] = true;
    syscfg_backend_t lbe = { mem_cfg_read, mem_cfg_write, &legacy };
    assert(syscfg_load(&lbe, &loaded_wifi) == 0);
    assert(loaded_wifi.seq == 5U);
    assert(loaded_wifi.board_rev == EPASS_BOARD_REV_B0_1);
    assert(!syscfg_has_wifi(&loaded_wifi));
    assert(loaded_wifi.wifi_auto_connect == 0U);
    assert(strcmp(syscfg_get_active_theme(&loaded_wifi), "prts") == 0);

    /* Simulate legacy 184-byte record (valid Wi-Fi tail, zero-filled THM1 tail) -> preserves Wi-Fi & defaults "prts" */
    assert(SYSCFG_V1_WIFI_SIZE == 184U);
    mem_syscfg_t legacy184 = {0};
    syscfg_data_t rec184;
    syscfg_defaults(&rec184);
    rec184.seq = 7U;
    syscfg_set_wifi(&rec184, "PRTS-5G", "Doctor#150", true);
    rec184.crc32 = syscfg_crc32(&rec184, offsetof(syscfg_data_t, crc32));
    memset((uint8_t *)&rec184 + SYSCFG_V1_WIFI_SIZE, 0, sizeof(rec184) - SYSCFG_V1_WIFI_SIZE);
    legacy184.slots[0] = rec184;
    legacy184.present[0] = true;
    syscfg_backend_t lbe184 = { mem_cfg_read, mem_cfg_write, &legacy184 };
    syscfg_data_t loaded184;
    assert(syscfg_load(&lbe184, &loaded184) == 0);
    assert(loaded184.seq == 7U);
    assert(strcmp(loaded184.wifi_ssid, "PRTS-5G") == 0);
    assert(strcmp(loaded184.wifi_pass, "Doctor#150") == 0);
    assert(loaded184.wifi_auto_connect == 1U);
    assert(strcmp(syscfg_get_active_theme(&loaded184), "prts") == 0);

    /* Full THM1 roundtrip preserves arbitrary custom theme ID & rejects invalid IDs */
    assert(syscfg_is_valid_theme_id("my_custom_01"));
    assert(syscfg_is_valid_theme_id("rhine-v2"));
    assert(!syscfg_is_valid_theme_id("../x"));
    assert(!syscfg_is_valid_theme_id("a/b"));
    assert(!syscfg_is_valid_theme_id("a\\b"));
    assert(!syscfg_is_valid_theme_id(""));
    assert(!syscfg_is_valid_theme_id("UpperCase"));

    syscfg_set_active_theme(&loaded184, "my_custom_01");
    assert(syscfg_save(&be, &loaded184) == 0);
    syscfg_data_t loaded_thm;
    assert(syscfg_load(&be, &loaded_thm) == 0);
    assert(strcmp(syscfg_get_active_theme(&loaded_thm), "my_custom_01") == 0);

    syscfg_set_active_theme(&loaded_thm, "../x");
    assert(strcmp(syscfg_get_active_theme(&loaded_thm), "prts") == 0);
    syscfg_set_active_theme(&loaded_thm, "a/b");
    assert(strcmp(syscfg_get_active_theme(&loaded_thm), "prts") == 0);
    syscfg_set_active_theme(&loaded_thm, "");
    assert(strcmp(syscfg_get_active_theme(&loaded_thm), "prts") == 0);

    syscfg_clear_wifi(&loaded_wifi);
    assert(!syscfg_has_wifi(&loaded_wifi));

    /* Verify boot_app ABI compatibility (still 72B base), parser, and persistence */
    assert(SYSCFG_V1_BASE_SIZE == 72U);
    assert(loaded_wifi.boot_app == EPASS_BOOT_APP_NONE);
    assert(strcmp(syscfg_boot_app_name(EPASS_BOOT_APP_NONE), "none") == 0);
    assert(strcmp(syscfg_boot_app_name(EPASS_BOOT_APP_BAMBU_PANEL), "bambu_panel") == 0);
    assert(strcmp(syscfg_boot_app_name(EPASS_BOOT_APP_USB_CAST), "usb_cast") == 0);
    uint8_t parsed_app = 0xFFU;
    assert(syscfg_parse_boot_app("bambu_panel", &parsed_app) && parsed_app == EPASS_BOOT_APP_BAMBU_PANEL);
    assert(syscfg_parse_boot_app("BAMBU", &parsed_app) && parsed_app == EPASS_BOOT_APP_BAMBU_PANEL);
    assert(syscfg_parse_boot_app("usb_cast", &parsed_app) && parsed_app == EPASS_BOOT_APP_USB_CAST);
    assert(syscfg_parse_boot_app("cast", &parsed_app) && parsed_app == EPASS_BOOT_APP_USB_CAST);
    assert(syscfg_parse_boot_app("menu", &parsed_app) && parsed_app == EPASS_BOOT_APP_NONE);
    assert(!syscfg_parse_boot_app("invalid_app", &parsed_app));

    loaded_wifi.boot_app = EPASS_BOOT_APP_BAMBU_PANEL;
    assert(syscfg_save(&be, &loaded_wifi) == 0);
    syscfg_data_t loaded_ba;
    assert(syscfg_load(&be, &loaded_ba) == 0);
    assert(loaded_ba.boot_app == EPASS_BOOT_APP_BAMBU_PANEL);

    syscfg_defaults(&loaded);
    assert(loaded.onboarding_done == 0U);
    assert(loaded.boot_app == EPASS_BOOT_APP_NONE);
    assert((loaded.migration_flags & SYSCFG_MIG_B01_DEFAULT_EPM) != 0U);
}

static void test_syscfg_b01_epm_migration(void)
{
    assert(SYSCFG_V1_BASE_SIZE == 72U);

    /* 1. Simulate legacy c1d753a B0.1 record stored on SPI-NAND (hw_configured=1,
     *    board_rev=B0_1, screen_type=LCD10, usb_mode=2 RNDIS, migration_flags=0). */
    mem_syscfg_t mem = {0};
    syscfg_backend_t be = { mem_cfg_read, mem_cfg_write, &mem };
    syscfg_data_t legacy_b01;
    syscfg_defaults(&legacy_b01);
    legacy_b01.seq = 3U;
    legacy_b01.board_rev = EPASS_BOARD_REV_B0_1;
    legacy_b01.screen_type = EPASS_SCREEN_LCD10_SSD2828;
    legacy_b01.swap_br = 1U;
    legacy_b01.usb_mode = 2U; /* Legacy USB_SVC_MODE_RNDIS */
    legacy_b01.hw_configured = 1U;
    legacy_b01.onboarding_done = 1U;
    legacy_b01.migration_flags = 0U; /* Pre-migration firmware left reserved[0] = 0 */
    legacy_b01.crc32 = syscfg_crc32(&legacy_b01, offsetof(syscfg_data_t, crc32));
    memset((uint8_t *)&legacy_b01 + SYSCFG_V1_BASE_SIZE, 0, sizeof(legacy_b01) - SYSCFG_V1_BASE_SIZE);
    mem.slots[1] = legacy_b01;
    mem.present[1] = true;

    syscfg_data_t cfg;
    assert(syscfg_load(&be, &cfg) == 0);
    assert(cfg.board_rev == EPASS_BOARD_REV_B0_1);
    assert(cfg.usb_mode == 2U);
    assert(cfg.migration_flags == 0U);

    /* First boot on new firmware migrates usb_mode 2 -> 5 and persists flag */
    assert(syscfg_migrate_b01_default_epm(&cfg));
    assert(cfg.usb_mode == 5U);
    assert((cfg.migration_flags & SYSCFG_MIG_B01_DEFAULT_EPM) != 0U);
    assert(syscfg_save(&be, &cfg) == 0);

    /* Second boot is idempotent (no-op) */
    syscfg_data_t reloaded;
    assert(syscfg_load(&be, &reloaded) == 0);
    assert(reloaded.usb_mode == 5U);
    assert(!syscfg_migrate_b01_default_epm(&reloaded));

    /* User manually switches back to RNDIS (usb_mode=2): must NOT be forced back to EPM */
    reloaded.usb_mode = 2U;
    assert(syscfg_save(&be, &reloaded) == 0);

    syscfg_data_t after_manual;
    assert(syscfg_load(&be, &after_manual) == 0);
    assert(after_manual.usb_mode == 2U);
    assert(!syscfg_migrate_b01_default_epm(&after_manual));
    assert(after_manual.usb_mode == 2U);

    /* Non-B0.1 board with legacy usb_mode=2 and migration_flags=0 is untouched */
    syscfg_data_t std_cfg;
    syscfg_defaults(&std_cfg);
    std_cfg.board_rev = EPASS_BOARD_REV_0_6;
    std_cfg.usb_mode = 2U;
    std_cfg.migration_flags = 0U;
    assert(!syscfg_migrate_b01_default_epm(&std_cfg));
    assert(std_cfg.usb_mode == 2U);
    assert(std_cfg.migration_flags == 0U);
}

static void test_vfs_path_mapping(void)
{
    char out[128];

    assert(vfs_resolve_path("/mnt/epass-data/assets/amiya.mp4", out, sizeof(out)));
    assert(strcmp(out, "1:/assets/amiya.mp4") == 0);

    assert(vfs_resolve_path("/sd/assets/amiya.mp4", out, sizeof(out)));
    assert(strcmp(out, "0:/assets/amiya.mp4") == 0);

    assert(vfs_resolve_path("/root/themes/rhodes.json", out, sizeof(out)));
    assert(strcmp(out, "0:/themes/rhodes.json") == 0);

    assert(vfs_resolve_path("/dispimg/boot.bin", out, sizeof(out)));
    assert(strcmp(out, "0:/dispimg/boot.bin") == 0);

    assert(vfs_resolve_path("1:/epass_cfg_a.bin", out, sizeof(out)));
    assert(strcmp(out, "1:/epass_cfg_a.bin") == 0);

    /* Human-readable MB / GB auto-unit formatting */
    char sz[32];
    vfs_format_kib_pair(80U * 1024U, 80U * 1024U, sz, sizeof(sz));
    assert(strcmp(sz, "80/80 MB") == 0);
    vfs_format_kib_pair(29793U * 1024U, 29793U * 1024U, sz, sizeof(sz));
    assert(strcmp(sz, "29.1/29.1 GB") == 0);
    vfs_format_kib(120U * 1024U * 1024U, sz, sizeof(sz));
    assert(strcmp(sz, "120.0 GB") == 0);
}

static void test_w25n01_942_block_mkfs(void)
{
    nand_dhara_dev_t dev;
    FATFS fs;
    FATFS *pfs = NULL;
    DWORD fre_clust = 0;
    uint8_t work[4096];

    sim_init_blocks(&s_sim, 1024U);
    nand_raw_ops_t ops = {
        .page_size = SIM_PAGE_SIZE,
        .pages_per_block = SIM_PPB,
        .start_block = 82U,
        .num_blocks = 1024U - 82U,
        .read_only = false,
        .is_bad = sim_is_bad,
        .mark_bad = sim_mark_bad,
        .erase = sim_erase,
        .prog = sim_prog,
        .read = sim_read,
        .ctx = &s_sim,
    };

    assert(nand_dhara_init(&dev, &ops, 4U) == 0);
    diskio_rtos_bind_nand(&dev);

    MKFS_PARM opt = { FM_ANY | FM_SFD, 0, 0, 0, 0 };
    assert(f_mkfs("1:", &opt, work, sizeof(work)) == FR_OK);
    assert(f_mount(&fs, "1:", 1) == FR_OK);
    assert(f_setlabel("1:EPASS-NAND") == FR_OK);
    assert(f_getfree("1:", &fre_clust, &pfs) == FR_OK && pfs != NULL);
    uint64_t total_mib = ((uint64_t)(pfs->n_fatent - 2U) * pfs->csize * 2048ULL) / (1024ULL * 1024ULL);
    printf("test_w25n01_942_block_mkfs: fs_type=%u total=%llu MiB\n",
           (unsigned)pfs->fs_type, (unsigned long long)total_mib);
    assert(total_mib >= 80ULL && total_mib <= 110ULL);

    /* 5-round operator directory create + rename + CTRL_SYNC + cold-boot DHARA resume */
    assert(f_mkdir("1:/assets") == FR_OK);
    assert(f_mkdir("1:/assets/op_alpha") == FR_OK);
    assert(f_mkdir("1:/assets/op_beta") == FR_OK);
    FIL fil;
    UINT bw = 0;
    const char *cfg_a = "{\"version\":2,\"name\":\"纯烬艾雅法拉\"}";
    const char *cfg_b = "{\"version\":1,\"name\":\"黍\"}";
    assert(f_open(&fil, "1:/assets/op_alpha/epconfig.json", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    assert(f_write(&fil, cfg_a, (UINT)strlen(cfg_a), &bw) == FR_OK && bw == strlen(cfg_a));
    assert(f_sync(&fil) == FR_OK && f_close(&fil) == FR_OK);
    assert(f_open(&fil, "1:/assets/op_beta/epconfig.json", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    assert(f_write(&fil, cfg_b, (UINT)strlen(cfg_b), &bw) == FR_OK && bw == strlen(cfg_b));
    assert(f_sync(&fil) == FR_OK && f_close(&fil) == FR_OK);

    for (int round = 0; round < 5; round++) {
        assert(f_rename("1:/assets", "1:/_assets_tmp") == FR_OK);
        assert(disk_ioctl(DISK_PDRV_NAND, CTRL_SYNC, NULL) == RES_OK);
        assert(f_rename("1:/_assets_tmp", "1:/assets") == FR_OK);
        assert(disk_ioctl(DISK_PDRV_NAND, CTRL_SYNC, NULL) == RES_OK);

        /* Simulate abrupt power loss & cold-boot DHARA resume without unmount */
        nand_dhara_deinit(&dev);
        assert(nand_dhara_init(&dev, &ops, 4U) == 0 && dev.resumed);
        diskio_rtos_bind_nand(&dev);
        assert(f_mount(&fs, "1:", 1) == FR_OK);

        FILINFO fno;
        assert(f_stat("1:/assets/op_alpha/epconfig.json", &fno) == FR_OK && fno.fsize == strlen(cfg_a));
        assert(f_stat("1:/assets/op_beta/epconfig.json", &fno) == FR_OK && fno.fsize == strlen(cfg_b));
    }

    assert(f_mount(NULL, "1:", 0) == FR_OK);
    nand_dhara_deinit(&dev);
    sim_free(&s_sim);
}

static uint8_t *s_sd_buf = NULL;
static uint32_t s_sd_secs = 0U;

static int sim_sd_read(uint32_t lba, uint32_t count, void *dst)
{
    if (!s_sd_buf || lba + count > s_sd_secs) return -1;
    memcpy(dst, s_sd_buf + (size_t)lba * 512U, (size_t)count * 512U);
    return 0;
}

static int sim_sd_write(uint32_t lba, uint32_t count, const void *src)
{
    if (!s_sd_buf || lba + count > s_sd_secs) return -1;
    memcpy(s_sd_buf + (size_t)lba * 512U, src, (size_t)count * 512U);
    return 0;
}

static bool sim_sd_present(void) { return s_sd_buf != NULL; }
static uint32_t sim_sd_count(void) { return s_sd_secs; }

static void test_sd_auto_expand(void)
{
    /* Simulate a 128 MiB TF card freshly flashed with the 52 MiB factory epass-sdcard.img */
    s_sd_secs = 128U * 2048U;
    s_sd_buf = (uint8_t *)calloc(s_sd_secs, 512U);
    assert(s_sd_buf != NULL);

    /* Place boot sentinels at LBA 16 (SPL), LBA 128 (RTOS), LBA 20480 (Bootloader) */
    memcpy(s_sd_buf + 16U * 512U, "SPL_SENTINEL", 12);
    memcpy(s_sd_buf + 128U * 512U, "FW__SENTINEL", 12);
    memcpy(s_sd_buf + 20480U * 512U, "BL__SENTINEL", 12);

    /* Factory MBR: Partition 1 at LBA 24576, 40 MiB (81920 sectors), FAT32 LBA (0x0C) */
    uint8_t *mbr = s_sd_buf;
    mbr[446 + 4] = 0x0C;
    uint32_t p1_start = 24576U;
    uint32_t p1_secs  = 40U * 2048U;
    memcpy(mbr + 446 + 8, &p1_start, 4);
    memcpy(mbr + 446 + 12, &p1_secs, 4);
    mbr[510] = 0x55; mbr[511] = 0xAA;

    /* Factory VBR at LBA 24576 with serial 0x20261220 and label "EPASS-SD   " */
    uint8_t *vbr = s_sd_buf + (size_t)p1_start * 512U;
    uint32_t serial = 0x20261220UL;
    memcpy(vbr + 67, &serial, 4);
    memcpy(vbr + 71, "EPASS-SD   ", 11);
    vbr[510] = 0x55; vbr[511] = 0xAA;

    diskio_sd_ops_t ops = {
        .read_blocks = sim_sd_read,
        .write_blocks = sim_sd_write,
        .is_present = sim_sd_present,
        .sector_count = sim_sd_count,
    };
    diskio_rtos_bind_sd(&ops);

    /* First mount must auto-expand 40 MiB -> ~116 MiB and mount cleanly */
    assert(vfs_storage_mount_sd() == 0);
    assert(memcmp(s_sd_buf + 16U * 512U, "SPL_SENTINEL", 12) == 0);
    assert(memcmp(s_sd_buf + 128U * 512U, "FW__SENTINEL", 12) == 0);
    assert(memcmp(s_sd_buf + 20480U * 512U, "BL__SENTINEL", 12) == 0);

    vfs_status_t st;
    vfs_storage_get_status(&st);
    printf("test_sd_auto_expand: mounted=%d total=%u MiB free=%u MiB\n",
           st.sd_mounted ? 1 : 0, st.sd_total_kib / 1024U, st.sd_free_kib / 1024U);
    assert(st.sd_mounted);
    assert(st.sd_total_kib >= 110U * 1024U);

    /* Verify write & idempotency (second auto-expand must be a no-op and preserve files) */
    FIL fil;
    UINT bw = 0;
    assert(f_open(&fil, "0:/assets/keep.txt", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
    assert(f_write(&fil, "ok", 2, &bw) == FR_OK && bw == 2);
    assert(f_close(&fil) == FR_OK);

    assert(vfs_storage_auto_expand_sd() == 0);
    FILINFO fno;
    assert(f_stat("0:/assets/keep.txt", &fno) == FR_OK && fno.fsize == 2);

    /* Safe reformat preserves boot sectors < 12 MiB and recreates full-capacity FAT32 */
    assert(vfs_storage_format_sd_safe() == 0);
    assert(memcmp(s_sd_buf + 16U * 512U, "SPL_SENTINEL", 12) == 0);
    assert(memcmp(s_sd_buf + 128U * 512U, "FW__SENTINEL", 12) == 0);
    assert(memcmp(s_sd_buf + 20480U * 512U, "BL__SENTINEL", 12) == 0);
    assert(f_stat("0:/assets/keep.txt", &fno) != FR_OK);
    assert(f_stat("0:/assets", &fno) == FR_OK);

    (void)f_mount(NULL, "0:", 0);
    diskio_rtos_bind_sd(NULL);
    free(s_sd_buf);
    s_sd_buf = NULL;
    s_sd_secs = 0U;
}

static void test_nand_anti_accidental_format_gate(void)
{
    /* 1. Pure decision matrix: ONLY virgin (!resumed && blank) allows auto-mkfs */
    assert(vfs_nand_should_auto_mkfs(false, true));
    assert(!vfs_nand_should_auto_mkfs(false, false));
    assert(!vfs_nand_should_auto_mkfs(true, true));
    assert(!vfs_nand_should_auto_mkfs(true, false));

    /* 2. Stale non-blank data (e.g. Linux UBIFS superblock) with !resumed must NOT auto-format */
    sim_init(&s_sim);
    nand_raw_ops_t ops = {
        .page_size = SIM_PAGE_SIZE,
        .pages_per_block = SIM_PPB,
        .start_block = 4U,
        .num_blocks = SIM_BLOCKS - 4U,
        .read_only = false,
        .is_bad = sim_is_bad,
        .mark_bad = sim_mark_bad,
        .erase = sim_erase,
        .prog = sim_prog,
        .read = sim_read,
        .ctx = &s_sim,
    };
    uint8_t ubifs_page[SIM_PAGE_SIZE];
    memset(ubifs_page, 0xFF, sizeof(ubifs_page));
    memcpy(ubifs_page, "UBI#", 4);
    assert(sim_prog(&s_sim, 4U * SIM_PPB, ubifs_page) == 0);

    vfs_storage_init(false);
    nand_dhara_dev_t *nd = vfs_get_nand_dhara();
    assert(nand_dhara_init(nd, &ops, 4U) == 0);
    assert(!nd->resumed);
    diskio_rtos_bind_nand(nd);

    assert(vfs_storage_mount_nand(true) == -5);
    assert(!vfs_storage_is_nand_mounted());
    assert(vfs_storage_is_nand_format_blocked());
    /* Confirm UBI# marker was NOT wiped */
    uint8_t check[4] = {0};
    assert(sim_read(&s_sim, 4U * SIM_PPB, 0, 4, check) == 0);
    assert(memcmp(check, "UBI#", 4) == 0);

    /* 3. Explicit forced format succeeds and mounts a clean FAT volume */
    assert(vfs_storage_format_nand_force() == 0);
    assert(vfs_storage_is_nand_mounted());
    assert(!vfs_storage_is_nand_format_blocked());

    /* 4. Corrupt FAT boot sector while DHARA FTL is valid (resumed == true):
     *    next boot mount MUST refuse auto-format to protect remaining sectors! */
    uint8_t zeros[SIM_PAGE_SIZE];
    memset(zeros, 0, sizeof(zeros));
    dhara_error_t derr = DHARA_E_NONE;
    assert(nand_dhara_write_sector(nd, 0U, zeros, &derr) == 0);
    assert(nand_dhara_sync(nd, &derr) == 0);
    (void)f_mount(NULL, "1:", 0);
    nand_dhara_deinit(nd);

    assert(nand_dhara_init(nd, &ops, 4U) == 0);
    assert(nd->resumed);
    diskio_rtos_bind_nand(nd);
    assert(vfs_storage_mount_nand(true) == -5);
    assert(!vfs_storage_is_nand_mounted());
    assert(vfs_storage_is_nand_format_blocked());

    nand_dhara_deinit(nd);
    diskio_rtos_bind_nand(NULL);
    sim_free(&s_sim);
}

int main(void)
{
    test_dhara_fatfs_powerloss();
    test_w25n01_942_block_mkfs();
    test_sd_auto_expand();
    test_syscfg_ab_recovery();
    test_syscfg_b01_epm_migration();
    test_vfs_path_mapping();
    test_nand_anti_accidental_format_gate();
    printf("test_storage: ALL PASSED\n");
    return 0;
}
