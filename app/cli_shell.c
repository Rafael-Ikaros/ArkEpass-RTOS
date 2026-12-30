#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli_shell.h"

#ifdef EPASS_HOST_TEST
static bool s_cli_host_fido_lock = false;
__attribute__((weak)) void fido_security_lock_set(bool active)
{
    s_cli_host_fido_lock = active;
}
__attribute__((weak)) bool fido_security_lock_is_active(void)
{
    return s_cli_host_fido_lock;
}
#else
#include "FreeRTOS.h"
#include "task.h"
#include "arm926_mem.h"
#include "bsp_ccu.h"
#include "bsp_timer.h"
#include "bsp_uart.h"
#include "bsp_wdt.h"
#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "bsp_dma_pool.h"
#include "bsp_pwm.h"
#include "bsp_lradc.h"
#include "bsp_disp.h"
#include "bsp_cedrus.h"
#include "plat_soc.h"
#include "config.h"
#include "suniv_regs.h"
#include "vfs_storage.h"
#include "diskio_rtos.h"
#include "ff.h"
#include "ui_host.h"
#include "ui_screens/ui_services.h"
#include "vdec/mp4_demux.h"
#include "vdec/h264_parser.h"
#include "vdec/h264_dpb.h"
#include "vdec/nalu.h"
#include "prts/prts.h"
#include "render/mediaplayer.h"
#include "usb_service.h"
#include "net_service.h"
#include "bsp_sdio.h"
#include "wifi/xr819_hif.h"
#include "wifi/wifi_sta.h"
#include "mpy_app_host.h"
#include "boot_splash.h"
#include "operator_catalog.h"
#include "screenshot_rtos.h"
#include "soft_clock.h"
#include "ota_updater.h"
#include "epass_fw_header.h"
#include "plat_soc.h"
#include "power_gov.h"
#include "epass_apps/epass_apps_rtos.h"
#include "fido/fido_vault.h"

extern bool firstboot_wizard_is_active(void);
extern void firstboot_wizard_remote_set(int rev, int screen, int swap_br, bool preview, bool confirm);

#ifndef EPASS_BIGSCREEN_LITE
extern prts_t g_prts;
extern mediaplayer_t g_mediaplayer;
#endif

extern size_t bsp_heap_total_bytes(void);
extern size_t bsp_heap_used_bytes(void);
extern size_t bsp_heap_free_bytes(void);
extern uint32_t bsp_rodata_calc_crc32(size_t *out_len);
extern uint32_t bsp_rodata_boot_crc32(void);
extern uint8_t __dma_pool_start__[];
extern uint8_t __dma_pool_end__[];
#endif

int cli_shell_tokenize(char *buf, char **argv, int max_args)
{
    int argc = 0;
    char *p = buf;

    while (*p && argc < max_args) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            argv[argc++] = p;
            while (*p && *p != q) {
                p++;
            }
            if (*p == q) {
                *p++ = '\0';
            }
        } else {
            argv[argc++] = p;
            while (*p && !isspace((unsigned char)*p)) {
                p++;
            }
            if (*p) {
                *p++ = '\0';
            }
        }
    }
    return argc;
}

static void cli_printf(cli_write_fn_t out, void *ctx, const char *fmt, ...)
{
    char buf[384];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    out(buf, ctx);
}

#ifndef EPASS_HOST_TEST
static void cmd_cache_bench(cli_write_fn_t out, void *ctx)
{
    uintptr_t dma_base = bsp_dma_pool_base();
    volatile uint32_t *cached = (volatile uint32_t *)malloc(256U * 1024U);
    volatile uint32_t *uncached = (volatile uint32_t *)bsp_dma_pool_alloc(256U * 1024U, 64U);
    uint64_t t0, t1, t2, t3;
    uint32_t sum1 = 0, sum2 = 0;

    if (!cached || !uncached) {
        if (cached) free((void *)cached);
        if (uncached) bsp_dma_pool_free((void *)uncached);
        cli_printf(out, ctx, "bench alloc(256K) failed (heap=%p dma=%p)\n",
                   (const void *)cached, (const void *)uncached);
        return;
    }
    uintptr_t cached_addr = (uintptr_t)cached;
    uintptr_t uncached_addr = (uintptr_t)uncached;

    for (uint32_t i = 0; i < 65536U; i++) {
        cached[i] = i;
        uncached[i] = i;
    }

    t0 = bsp_timer_get_us64();
    for (int r = 0; r < 16; r++) {
        for (uint32_t i = 0; i < 65536U; i++) {
            sum1 += cached[i];
        }
    }
    t1 = bsp_timer_get_us64();

    t2 = bsp_timer_get_us64();
    for (int r = 0; r < 16; r++) {
        for (uint32_t i = 0; i < 65536U; i++) {
            sum2 += uncached[i];
        }
    }
    t3 = bsp_timer_get_us64();

    free((void *)cached);
    bsp_dma_pool_free((void *)uncached);
    cli_printf(out, ctx,
               "4 MiB read bench:\n"
               "  Cacheable DDR1   (0x%08lx) : %llu us (sum=0x%08lx)\n"
               "  Non-Cacheable DMA(0x%08lx, pool=0x%08lx): %llu us (sum=0x%08lx)\n",
               (unsigned long)cached_addr,
               (unsigned long long)(t1 - t0), (unsigned long)sum1,
               (unsigned long)uncached_addr, (unsigned long)dma_base,
               (unsigned long long)(t3 - t2), (unsigned long)sum2);
}

static uint32_t memtest_xorshift32(uint32_t x)
{
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

static uint32_t memtest_verify_buf(volatile uint32_t *buf, size_t words,
                                   uint32_t mode, uint32_t seed,
                                   bool flush_cache,
                                   uintptr_t *first_addr, uint32_t *first_exp, uint32_t *first_got)
{
    if (mode == 0U) {
        /* PRBS32 full-bit toggle */
        uint32_t s = seed ? seed : 0x13579BDFUL;
        for (size_t i = 0U; i < words; i++) {
            s = memtest_xorshift32(s);
            buf[i] = s;
        }
        if (flush_cache) arm926_dcache_clean_invalidate_all();
        uint32_t errs = 0U;
        s = seed ? seed : 0x13579BDFUL;
        for (size_t i = 0U; i < words; i++) {
            s = memtest_xorshift32(s);
            uint32_t got = buf[i];
            if (got != s) {
                if (errs == 0U && first_addr && *first_addr == 0U) {
                    *first_addr = (uintptr_t)&buf[i];
                    *first_exp  = s;
                    *first_got  = got;
                }
                errs++;
            }
        }
        return errs;
    }

    if (mode == 1U) {
        /* Inverted address pattern */
        for (size_t i = 0U; i < words; i++) {
            uint32_t a = (uint32_t)(uintptr_t)&buf[i];
            buf[i] = ~(a ^ seed);
        }
        if (flush_cache) arm926_dcache_clean_invalidate_all();
        uint32_t errs = 0U;
        for (size_t i = 0U; i < words; i++) {
            uint32_t a = (uint32_t)(uintptr_t)&buf[i];
            uint32_t exp = ~(a ^ seed);
            uint32_t got = buf[i];
            if (got != exp) {
                if (errs == 0U && first_addr && *first_addr == 0U) {
                    *first_addr = (uintptr_t)&buf[i];
                    *first_exp  = exp;
                    *first_got  = got;
                }
                errs++;
            }
        }
        return errs;
    }

    if (mode == 2U) {
        /* Checkerboard 0x55AA55AA / 0xAA55AA55 for DQ SSN stress */
        for (size_t i = 0U; i < words; i++) {
            buf[i] = (i & 1U) ? 0xAA55AA55UL : 0x55AA55AAUL;
        }
        if (flush_cache) arm926_dcache_clean_invalidate_all();
        uint32_t errs = 0U;
        for (size_t i = 0U; i < words; i++) {
            uint32_t exp = (i & 1U) ? 0xAA55AA55UL : 0x55AA55AAUL;
            uint32_t got = buf[i];
            if (got != exp) {
                if (errs == 0U && first_addr && *first_addr == 0U) {
                    *first_addr = (uintptr_t)&buf[i];
                    *first_exp  = exp;
                    *first_got  = got;
                }
                errs++;
            }
        }
        return errs;
    }

    /* Mode 3: Row-hammer / bank-stride stress (alternating 4 KiB rows) */
    const size_t stride = 1024U; /* 4 KiB = 1024 uint32_t words */
    for (size_t i = 0U; i < words; i++) {
        buf[i] = ((i / stride) & 1U) ? 0xFFFFFFFFUL : 0x00000000UL;
    }
    if (flush_cache) arm926_dcache_clean_invalidate_all();
    /* Hammer odd rows 16x across adjacent even victim rows */
    for (int h = 0; h < 16; h++) {
        uint32_t pat = (h & 1) ? 0xFFFFFFFFUL : 0x5A5AA5A5UL;
        for (size_t row = stride; row < words; row += stride * 2U) {
            buf[row] = pat;
            if (row + 16U < words) buf[row + 16U] = ~pat;
        }
        if (flush_cache) arm926_dcache_clean_invalidate_all();
    }
    /* Verify even victim rows remained undisturbed */
    uint32_t errs = 0U;
    for (size_t row = 0U; row < words; row += stride * 2U) {
        size_t end = (row + stride < words) ? (row + stride) : words;
        for (size_t i = row; i < end; i++) {
            uint32_t got = buf[i];
            if (got != 0x00000000UL) {
                if (errs == 0U && first_addr && *first_addr == 0U) {
                    *first_addr = (uintptr_t)&buf[i];
                    *first_exp  = 0x00000000UL;
                    *first_got  = got;
                }
                errs++;
            }
        }
    }
    return errs;
}

static void cmd_memtest(int argc, char **argv, cli_write_fn_t out, void *ctx)
{
    uint32_t req_mb = (argc >= 2) ? (uint32_t)strtoul(argv[1], NULL, 10) : 4U;
    uint32_t loops  = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 10) : 3U;
    if (req_mb < 1U)  req_mb = 1U;
    if (req_mb > 16U) req_mb = 16U;
    if (loops < 1U)   loops = 1U;
    if (loops > 50U)  loops = 50U;

    size_t avail_mb = bsp_heap_free_bytes() / (1024U * 1024U);
    if (avail_mb > 2U && req_mb > avail_mb - 2U) {
        req_mb = (uint32_t)(avail_mb - 2U);
    }
    if (req_mb < 1U) req_mb = 1U;

    size_t bytes = (size_t)req_mb * 1024U * 1024U;
    volatile uint32_t *buf = (volatile uint32_t *)malloc(bytes);
    while (!buf && req_mb > 1U) {
        req_mb--;
        bytes = (size_t)req_mb * 1024U * 1024U;
        buf = (volatile uint32_t *)malloc(bytes);
    }
    if (!buf) {
        cli_printf(out, ctx, "memtest: malloc(%u MiB) failed (free=%u KiB)\n",
                   (unsigned)req_mb, (unsigned)(bsp_heap_free_bytes() / 1024U));
        return;
    }

    size_t dma_bytes = 256U * 1024U;
    volatile uint32_t *dma_buf = (volatile uint32_t *)bsp_dma_pool_alloc(dma_bytes, 4096U);

    uint32_t dram_mhz = bsp_ccu_get_dram_hz() / 1000000UL;
    uint32_t cpu_mhz  = bsp_ccu_get_cpu_hz() / 1000000UL;
    uint32_t boot_crc = bsp_rodata_boot_crc32();
    cli_printf(out, ctx,
               "[memtest] start: %u MiB heap @ 0x%08lx%s, loops=%u, CPU=%lu MHz, DRAM=%lu MHz, boot .rodata=0x%08lx\n",
               (unsigned)req_mb, (unsigned long)(uintptr_t)buf,
               dma_buf ? " + 256 KiB uncached DMA" : "",
               (unsigned)loops, (unsigned long)cpu_mhz, (unsigned long)dram_mhz,
               (unsigned long)boot_crc);

    uint64_t t0 = bsp_timer_get_us64();
    uint32_t total_errs = 0U;
    uint32_t rodata_errs = 0U;
    uintptr_t first_addr = 0U;
    uint32_t first_exp = 0U, first_got = 0U;
    size_t words = bytes / sizeof(uint32_t);
    size_t dma_words = dma_bytes / sizeof(uint32_t);

    for (uint32_t lp = 0U; lp < loops; lp++) {
        uint32_t lp_errs = 0U;
        for (uint32_t mode = 0U; mode < 4U; mode++) {
            uint32_t seed = 0xA55A1234UL ^ (lp * 0x9E3779B9UL) ^ (mode * 0x10203040UL);
            lp_errs += memtest_verify_buf(buf, words, mode, seed, true,
                                          &first_addr, &first_exp, &first_got);
            if (dma_buf) {
                lp_errs += memtest_verify_buf(dma_buf, dma_words, mode, seed ^ 0x5555AAAAUL, false,
                                              &first_addr, &first_exp, &first_got);
            }
            bsp_wdt_kick();
            vTaskDelay(1);
        }

        arm926_dcache_clean_invalidate_all();
        size_t rlen = 0U;
        uint32_t cur_crc = bsp_rodata_calc_crc32(&rlen);
        bool crc_ok = (cur_crc == boot_crc);
        if (!crc_ok) rodata_errs++;
        total_errs += lp_errs;

        cli_printf(out, ctx, "  loop %u/%u: dram_errs=%lu  .rodata=0x%08lx (%s)\n",
                   (unsigned)(lp + 1U), (unsigned)loops,
                   (unsigned long)lp_errs, (unsigned long)cur_crc,
                   crc_ok ? "OK" : "CORRUPT!");
    }

    uint64_t dt_ms = (bsp_timer_get_us64() - t0) / 1000ULL;
    free((void *)buf);
    if (dma_buf) bsp_dma_pool_free((void *)dma_buf);

    if (total_errs > 0U || rodata_errs > 0U) {
        cli_printf(out, ctx,
                   "[memtest] FAIL in %llu ms: dram_errs=%lu rodata_mismatches=%lu first=0x%08lx exp=0x%08lx got=0x%08lx xor=0x%08lx\n",
                   (unsigned long long)dt_ms, (unsigned long)total_errs, (unsigned long)rodata_errs,
                   (unsigned long)first_addr, (unsigned long)first_exp,
                   (unsigned long)first_got, (unsigned long)(first_exp ^ first_got));
    } else {
        cli_printf(out, ctx,
                   "[memtest] PASS in %llu ms (0 errors across %u MiB x %u loops x 4 patterns + .rodata CRC32 verified)\n",
                   (unsigned long long)dt_ms, (unsigned)req_mb, (unsigned)loops);
    }
}

static bool spinand_is_zero_oob_fake_bad(const spinand_info_t *ni, uint32_t blk)
{
    uint8_t oob0[64];
    uint8_t oob1[64];

    if (!ni || blk < EPASS_NAND_DATA_START_BLOCK || blk >= ni->num_blocks ||
        ni->oob_size < 64U || ni->pages_per_block < 2U) {
        return false;
    }
    uint32_t p0 = blk * ni->pages_per_block;
    if (bsp_spinand_read_oob(p0, 0U, oob0, 64U) != 0) {
        return false;
    }
    if (bsp_spinand_read_oob(p0 + 1U, 0U, oob1, 64U) != 0) {
        return false;
    }
    /* W25M02GV / W25N01GV 2K+64B layout: 4 sectors x (8B user OOB + 8B HW ECC).
     * Require all 8 user OOB slices across page 0 & page 1 to be 0x00 with valid ECC. */
    for (size_t sec = 0U; sec < 4U; sec++) {
        size_t base = sec * 16U;
        for (size_t i = 0U; i < 8U; i++) {
            if (oob0[base + i] != 0x00U || oob1[base + i] != 0x00U) {
                return false;
            }
        }
    }
    return true;
}

static void cmd_ps(cli_write_fn_t out, void *ctx)
{
    char *stats_buf = (char *)malloc(2048);
    if (!stats_buf) {
        cli_printf(out, ctx, "OOM\n");
        return;
    }
    cli_printf(out, ctx, "Name            State   Prio    Stack   Num\n");
    cli_printf(out, ctx, "-------------------------------------------\n");
    vTaskList(stats_buf);
    out(stats_buf, ctx);
    free(stats_buf);
}
#endif

void cli_shell_process_line(const char *line, cli_write_fn_t out, void *ctx)
{
    char work[256];
    char *argv[16];
    int argc;

    if (!line || !out) {
        return;
    }
    if (fido_security_lock_is_active()) {
        cli_printf(out, ctx, "[fido] CLI locked in hardware security mode (exit on device first)\n");
        return;
    }
    snprintf(work, sizeof(work), "%s", line);
    argc = cli_shell_tokenize(work, argv, 16);
    if (argc == 0) {
        return;
    }

    if (strcmp(argv[0], "help") == 0) {
        out("ArkEPass FreeRTOS CLI commands:\n"
            "  help          - Show this help\n"
            "  info          - SoC clocks, uptime, MMU/DMA & heap summary\n"
            "  ps            - List FreeRTOS tasks and stack watermarks\n"
            "  oc <mhz>      - Lock CPU PLL frequency (48..600 MHz, disables governor)\n"
            "  power [status|auto|eco|video_eco <on|off>|lock <mhz>] - Dynamic CPU governor & WFI stats\n"
            "  bench         - Compare Cacheable DDR1 vs Non-Cacheable DMA pool speed\n"
            "  memtest [mb] [loops] - Stress-test DDR1 (PRBS/inv-addr/checker/row-hammer) & .rodata CRC32\n"
            "  dbg           - Dump Timer0/INTC/CPSR diagnostic registers\n"
            "  sd [test]     - Probe/mount TF card and run non-destructive R/W test\n"
            "  nand [read p|oob p|scan [s [e]]|scrub_fake_bb [YES]|speed mhz|stats reset|format YES] - SPI-NAND diag & maintenance\n"
            "  ls [path]     - List FatFs directory (e.g. ls 0:/ or ls /assets)\n"
            "  df            - Show mounted storage volume sizes & syscfg\n"
            "  syscfg [set k v|save] - View/update persistent config\n"
            "  disp [init|test|swap|frm|pol|drv|g6cmd|dump|stat] - Display init & TCON0/GC9503 debug\n"
            "  bl <0..255>   - Set PWM0 backlight brightness\n"
            "  adc           - Read LRADC keys & GPADC battery ADC\n"
            "  bat           - Read calibrated GPADC battery voltage, OCV%% & charging\n"
            "  hwc [on <pct> [chrg]|off] - Control DEBE 64x64 HWC battery overlay\n"
            "  sdrot [deg]   - Self-test Cedrus VE SDROT hardware rotation (0/90/180/270)\n"
            "  panic [preview|hard] - Preview DEBE visual panic screen (or trigger panic)\n"
            "  ui [start|status|scr <name>|key <k>] - Control LVGL UI & inject keys\n"
            "  prts [status|op <i>|reload] - Inspect/control PRTS & live video\n"
            "  vdec [test [path] [loops]|park] - Cedrus H.264 decode + DEFE scanout\n"
            "  usb [status|mode <epm|mtp|cdc|rndis|msc|none>] - Control CherryUSB gadget\n"
            "  net           - Show RNDIS + LwIP IP/DHCP/Telnet/HTTP status\n"
            "  mpy [list|demo|eval <code>|run <path>] - Run MicroPython v1.24 + epass API\n"
            "  app [list|run|switch <slug> [path]|stop] - Launch/switch/stop native C apps\n"
            "  bootapp [none|bambu_panel|usb_cast]      - Get/set default boot auto-launch app\n"
            "  splash [0|1|preview <0|1>] - Switch/preview boot style (0=clean, 1=BIOS)\n"
            "  screenshot [path]          - Capture full-layer DEBE composite BMP\n"
            "  time [set <epoch> [tz]]    - Show or set soft wall-clock\n"
            "  catalog [save|dump]        - Inspect/refresh operator .catalog.json\n"
            "  reboot        - Reboot SoC via watchdog\n",
            ctx);
        return;
    }

#ifdef EPASS_HOST_TEST
    cli_printf(out, ctx, "OK:%s:%d\n", argv[0], argc);
#else
    if (strcmp(argv[0], "info") == 0) {
        uint64_t up_ms = bsp_timer_get_us64() / 1000ULL;
        const plat_soc_info_t *soc = plat_soc_get_info();
        power_gov_status_t pgs;
        power_gov_get_status(&pgs);
        cli_printf(out, ctx,
                   "ArkEPass RTOS (%s %u MiB / ARM926EJ-S)\n"
                   "  CPU=%lu MHz (gov=%s idle=%lu%%)  DRAM=%lu MHz  PLL_PERIPH=%lu MHz  AHB=%lu MHz  APB=%lu MHz\n"
                   "  Uptime=%llu ms  Tick=%lu Hz (%lu ticks)\n"
                   "  Heap=%u / %u KiB used   DMA Pool=%u MiB @ 0x%08lx\n",
                   soc ? soc->soc_name : "F1C",
                   soc ? (unsigned)soc->dram_mib : 64U,
                   (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL),
                   power_gov_mode_name(pgs.mode),
                   (unsigned long)pgs.idle_pct,
                   (unsigned long)(bsp_ccu_get_dram_hz() / 1000000UL),
                   (unsigned long)(bsp_ccu_get_periph_hz() / 1000000UL),
                   (unsigned long)(bsp_ccu_get_ahb_hz() / 1000000UL),
                   (unsigned long)(bsp_ccu_get_apb_hz() / 1000000UL),
                   (unsigned long long)up_ms,
                   (unsigned long)configTICK_RATE_HZ,
                   (unsigned long)xTaskGetTickCount(),
                   (unsigned int)(bsp_heap_used_bytes() / 1024U),
                   (unsigned int)(bsp_heap_total_bytes() / 1024U),
                   (unsigned int)(bsp_dma_pool_total() / (1024U * 1024U)),
                   (unsigned long)bsp_dma_pool_base());
    } else if (strcmp(argv[0], "ps") == 0) {
        cmd_ps(out, ctx);
    } else if (strcmp(argv[0], "dmesg") == 0) {
        uint32_t want = 2048U;
        if (argc >= 2) {
            unsigned long v = strtoul(argv[1], NULL, 10);
            if (v > 0UL) {
                want = (uint32_t)v;
            }
        }
        if (want > 4096U) {
            want = 4096U;
        }
        char *lbuf = (char *)malloc((size_t)want + 1U);
        if (!lbuf) {
            cli_printf(out, ctx, "dmesg: OOM\n");
            return;
        }
        size_t n = bsp_log_ring_copy_tail(lbuf, (size_t)want + 1U);
        if (n == 0U) {
            cli_printf(out, ctx, "(dmesg empty)\n");
        } else {
            out(lbuf, ctx);
            if (lbuf[n - 1U] != '\n') {
                out("\n", ctx);
            }
        }
        free(lbuf);
    } else if (strcmp(argv[0], "oc") == 0) {
        if (argc < 2) {
            cli_printf(out, ctx, "Usage: oc <mhz> (e.g. oc 336 / oc 480 / oc 600)\n");
        } else {
            uint32_t mhz = (uint32_t)strtoul(argv[1], NULL, 10);
            uint32_t actual = power_gov_lock_mhz(mhz);
            cli_printf(out, ctx, "CPU clock locked: %lu Hz (use 'power eco' or 'power auto' to resume scaling)\n",
                       (unsigned long)actual);
        }
    } else if (strcmp(argv[0], "power") == 0) {
        if (argc >= 2 && strcmp(argv[1], "auto") == 0) {
            power_gov_set_mode(POWER_GOV_MODE_AUTO);
            cli_printf(out, ctx, "Power governor -> auto (600 <-> 480 MHz)\n");
        } else if (argc >= 2 && strcmp(argv[1], "eco") == 0) {
            power_gov_set_mode(POWER_GOV_MODE_ECO);
            cli_printf(out, ctx, "Power governor -> eco (600 <-> 336 MHz)\n");
        } else if (argc >= 3 && strcmp(argv[1], "video_eco") == 0) {
            bool en = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0);
            power_gov_set_video_eco(en);
            cli_printf(out, ctx, "Power video_eco (15Hz scanout throttle @ 336MHz ECO) -> %s\n",
                       en ? "ON" : "OFF");
        } else if (argc >= 3 && strcmp(argv[1], "lock") == 0) {
            uint32_t mhz = (uint32_t)strtoul(argv[2], NULL, 10);
            uint32_t actual = power_gov_lock_mhz(mhz);
            cli_printf(out, ctx, "Power governor -> locked @ %lu MHz\n",
                       (unsigned long)(actual / 1000000UL));
        } else if (argc >= 2 && strcmp(argv[1], "status") != 0) {
            cli_printf(out, ctx, "Usage: power [status|auto|eco|video_eco <on|off>|lock <mhz>]\n");
        } else {
            power_gov_status_t st;
            power_gov_get_status(&st);
            char busy_str[64];
            size_t bp = 0U;
            busy_str[0] = '\0';
            if (st.busy_mask & POWER_BUSY_UI)    bp += (size_t)snprintf(busy_str + bp, sizeof(busy_str) - bp, "%sUI",   bp ? "," : "");
            if (st.busy_mask & POWER_BUSY_USB)   bp += (size_t)snprintf(busy_str + bp, sizeof(busy_str) - bp, "%sUSB",  bp ? "," : "");
            if (st.busy_mask & POWER_BUSY_WIFI)  bp += (size_t)snprintf(busy_str + bp, sizeof(busy_str) - bp, "%sWIFI", bp ? "," : "");
            if (st.busy_mask & POWER_BUSY_NET)   bp += (size_t)snprintf(busy_str + bp, sizeof(busy_str) - bp, "%sNET",  bp ? "," : "");
            if (st.busy_mask & POWER_BUSY_APP)   bp += (size_t)snprintf(busy_str + bp, sizeof(busy_str) - bp, "%sAPP",  bp ? "," : "");
            if (st.busy_mask & POWER_BUSY_EVENT) bp += (size_t)snprintf(busy_str + bp, sizeof(busy_str) - bp, "%sEVT",  bp ? "," : "");
            if (bp == 0U) snprintf(busy_str, sizeof(busy_str), "none");
            cli_printf(out, ctx,
                       "Power Governor: mode=%s  cur=%lu MHz  target=%lu MHz  switches=%lu  video_eco=%s\n"
                       "  Idle: %lu%%  idle_ticks=%lu  wfi=%lu  busy=[%s]\n",
                       power_gov_mode_name(st.mode),
                       (unsigned long)st.current_mhz,
                       (unsigned long)st.target_mhz,
                       (unsigned long)st.switch_count,
                       st.video_eco ? "on" : "off",
                       (unsigned long)st.idle_pct,
                       (unsigned long)st.idle_ticks,
                       (unsigned long)st.wfi_count,
                       busy_str);
        }
    } else if (strcmp(argv[0], "bench") == 0) {
        cmd_cache_bench(out, ctx);
    } else if (strcmp(argv[0], "memtest") == 0) {
        cmd_memtest(argc, argv, out, ctx);
    } else if (strcmp(argv[0], "dbg") == 0) {
        extern volatile uint32_t ulCriticalNesting;
        uint32_t cpsr;
        __asm volatile ("mrs %0, cpsr" : "=r"(cpsr));
        cli_printf(out, ctx,
                   "TMR: IRQ_EN=0x%08lx IRQ_ST=0x%08lx CTL0=0x%08lx INTVAL0=0x%08lx CNT0=0x%08lx\n"
                   "INTC: EN0=0x%08lx MASK0=0x%08lx PEND0=0x%08lx\n"
                   "CPU: CPSR=0x%08lx critNest=%lu sched=%d tick=%lu\n",
                   (unsigned long)REG32(SUNIV_TIMER_BASE + 0x00),
                   (unsigned long)REG32(SUNIV_TIMER_BASE + 0x04),
                   (unsigned long)REG32(SUNIV_TIMER_BASE + 0x10),
                   (unsigned long)REG32(SUNIV_TIMER_BASE + 0x14),
                   (unsigned long)REG32(SUNIV_TIMER_BASE + 0x18),
                   (unsigned long)REG32(SUNIV_INTC_BASE + 0x20),
                   (unsigned long)REG32(SUNIV_INTC_BASE + 0x30),
                   (unsigned long)REG32(SUNIV_INTC_BASE + 0x10),
                   (unsigned long)cpsr,
                   (unsigned long)ulCriticalNesting,
                   (int)xTaskGetSchedulerState(),
                   (unsigned long)xTaskGetTickCount());
    } else if (strcmp(argv[0], "sd") == 0) {
        if (argc >= 2 && strcmp(argv[1], "init") == 0) {
            int rc = vfs_storage_mount_sd();
            cli_printf(out, ctx, "sd mount rc=%d\n", rc);
        }
        const mmc_card_info_t *ci = bsp_mmc_get_info();
        if (!ci) {
            int rc = vfs_storage_mount_sd();
            ci = bsp_mmc_get_info();
            if (!ci) {
                cli_printf(out, ctx, "No SD card detected (init rc=%d)\n", rc);
                return;
            }
        }
        cli_printf(out, ctx,
                   "SD Card: %lu MiB (%lu sectors), width=%u-bit, clk=%lu MHz, %s\n",
                   (unsigned long)(ci->capacity_bytes / (1024ULL * 1024ULL)),
                   (unsigned long)ci->sector_count,
                   (unsigned int)ci->bus_width,
                   (unsigned long)(ci->clock_hz / 1000000UL),
                   ci->high_capacity ? "SDHC/SDXC" : "SDSC");
        if (argc >= 2 && strcmp(argv[1], "test") == 0) {
            FIL fil;
            UINT bw = 0, br = 0;
            uint8_t tx[256], rx[256];
            for (int i = 0; i < 256; i++) {
                tx[i] = (uint8_t)(i ^ 0x5AU);
            }
            if (f_open(&fil, "0:/.rtos_m2_test.bin", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
                FRESULT fr1 = f_write(&fil, tx, sizeof(tx), &bw);
                f_close(&fil);
                FRESULT fr2 = f_open(&fil, "0:/.rtos_m2_test.bin", FA_READ);
                FRESULT fr3 = (fr2 == FR_OK) ? f_read(&fil, rx, sizeof(rx), &br) : fr2;
                if (fr2 == FR_OK) {
                    f_close(&fil);
                }
                f_unlink("0:/.rtos_m2_test.bin");
                bool ok = (fr1 == FR_OK && fr3 == FR_OK && bw == sizeof(tx) && br == sizeof(rx) && memcmp(tx, rx, sizeof(tx)) == 0);
                cli_printf(out, ctx, "SD FatFs R/W verify: %s (bw=%u br=%u)\n", ok ? "PASS" : "FAIL", (unsigned)bw, (unsigned)br);
            } else {
                cli_printf(out, ctx, "SD FatFs open failed (is card FAT/exFAT formatted?)\n");
            }
        }
    } else if (strcmp(argv[0], "nand") == 0) {
        const spinand_info_t *ni = bsp_spinand_get_info();
        if (!ni) {
            int rc = bsp_spinand_init(true);
            ni = bsp_spinand_get_info();
            if (!ni) {
                cli_printf(out, ctx, "SPI-NAND probe failed (rc=%d)\n", rc);
                return;
            }
        }
        cli_printf(out, ctx,
                   "SPI-NAND: %s ID=%02x:%02x:%02x page=%lu oob=%lu ppb=%lu blocks=%lu ro=%d\n",
                   ni->name, ni->id[0], ni->id[1], ni->id[2],
                   (unsigned long)ni->page_size, (unsigned long)ni->oob_size,
                   (unsigned long)ni->pages_per_block, (unsigned long)ni->num_blocks,
                   bsp_spinand_is_read_only() ? 1 : 0);
        {
            uint8_t uid[16];
            if (bsp_spinand_get_unique_id(uid)) {
                cli_printf(out, ctx,
                           "  UID=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x\n",
                           uid[0], uid[1], uid[2], uid[3], uid[4], uid[5], uid[6], uid[7],
                           uid[8], uid[9], uid[10], uid[11], uid[12], uid[13], uid[14], uid[15]);
            }
        }
        if (argc >= 2 && strcmp(argv[1], "stats") == 0 && argc >= 3 && strcmp(argv[2], "reset") == 0) {
            bsp_spinand_reset_stats();
            diskio_rtos_reset_nand_stats();
            cli_printf(out, ctx, "SPI-NAND & DHARA stats reset\n");
            return;
        }
        if (argc >= 3 && strcmp(argv[1], "speed") == 0) {
            uint32_t mhz = (uint32_t)strtoul(argv[2], NULL, 0);
            if (mhz < 5U) mhz = 5U;
            if (mhz > 60U) mhz = 60U;
            bsp_spinand_set_speed(mhz * 1000000UL);
            cli_printf(out, ctx, "SPI-NAND SPI0 speed set to %lu MHz\n", (unsigned long)mhz);
            return;
        }
        {
            spinand_stats_t ns;
            diskio_nand_stats_t ds;
            bsp_spinand_get_stats(&ns);
            diskio_rtos_get_nand_stats(&ds);
            cli_printf(out, ctx,
                       "  SPI0=%lu MHz  ok(rd=%lu pg=%lu er=%lu late=%lu ecc_corr=%lu)\n"
                       "  SPI-err(xfer=%lu tmo=%lu ecc=%lu ef=%lu pf=%lu last: rc=%ld op=%lu page=%lu st=0x%02x)\n"
                       "  DHARA-err(rd=%lu wr=%lu sync=%lu trim=%lu last: err=%ld op=%lu sec=%lu)\n",
                       (unsigned long)(ns.spi_hz / 1000000UL),
                       (unsigned long)ns.read_ok, (unsigned long)ns.prog_ok,
                       (unsigned long)ns.erase_ok, (unsigned long)ns.wait_late_ok,
                       (unsigned long)ns.ecc_corrected,
                       (unsigned long)ns.err_spi_xfer, (unsigned long)ns.err_wait_tmo,
                       (unsigned long)ns.err_ecc_uncor, (unsigned long)ns.err_erase_fail,
                       (unsigned long)ns.err_prog_fail, (long)ns.last_err_rc,
                       (unsigned long)ns.last_err_op, (unsigned long)ns.last_err_page,
                       (unsigned)ns.last_err_st,
                       (unsigned long)ds.read_err, (unsigned long)ds.write_err,
                       (unsigned long)ds.sync_err, (unsigned long)ds.trim_err,
                       (long)ds.last_dhara_err, (unsigned long)ds.last_op,
                       (unsigned long)ds.last_sector);
        }
        if (argc >= 2 && strcmp(argv[1], "scrub_fake_bb") == 0) {
            bool do_erase = (argc >= 3 && strcmp(argv[2], "YES") == 0);
            if (do_erase && bsp_spinand_is_read_only()) {
                cli_printf(out, ctx, "Refusing scrub_fake_bb while SPI-NAND is read-only.\n");
                return;
            }
            uint32_t s_blk = EPASS_NAND_DATA_START_BLOCK;
            uint32_t e_blk = (ni->num_blocks > 0U) ? (ni->num_blocks - 1U) : 0U;
            if (s_blk > e_blk) {
                cli_printf(out, ctx, "Invalid NAND data range [%lu..%lu]\n",
                           (unsigned long)s_blk, (unsigned long)e_blk);
                return;
            }
            uint32_t bad_total = 0U, matched = 0U, skipped = 0U;
            uint32_t erased = 0U, erase_err = 0U, verify_fail = 0U;
            uint32_t skipped_printed = 0U, err_printed = 0U;

            for (uint32_t blk = s_blk; blk <= e_blk; blk++) {
                uint8_t bbm[2] = {0xFFU, 0xFFU};
                int rc = bsp_spinand_read_oob(blk * ni->pages_per_block, 0U, bbm, 2U);
                bool is_bad = (rc != 0 && rc != -5) || (bbm[0] != 0xFFU);
                if (!is_bad) {
                    continue;
                }
                bad_total++;
                if (!spinand_is_zero_oob_fake_bad(ni, blk)) {
                    skipped++;
                    if (skipped_printed < 16U) {
                        cli_printf(out, ctx, "  skip non-fake bad blk=%lu (rc=%d bbm=%02x:%02x)\n",
                                   (unsigned long)blk, rc, (unsigned)bbm[0], (unsigned)bbm[1]);
                        skipped_printed++;
                    }
                    continue;
                }
                matched++;
                if (!do_erase) {
                    continue;
                }
                if ((matched & 15U) == 0U) {
                    bsp_wdt_kick();
                }
                int erc = bsp_spinand_erase_block(blk);
                if (erc != 0) {
                    erase_err++;
                    if (err_printed < 16U) {
                        cli_printf(out, ctx, "  erase FAIL blk=%lu rc=%d\n",
                                   (unsigned long)blk, erc);
                        err_printed++;
                    }
                    continue;
                }
                uint8_t vbbm[2] = {0x00U, 0x00U};
                int vrc = bsp_spinand_read_oob(blk * ni->pages_per_block, 0U, vbbm, 2U);
                if (vrc == 0 && vbbm[0] == 0xFFU) {
                    erased++;
                } else {
                    verify_fail++;
                    if (err_printed < 16U) {
                        cli_printf(out, ctx, "  verify FAIL blk=%lu rc=%d bbm=%02x:%02x\n",
                                   (unsigned long)blk, vrc, (unsigned)vbbm[0], (unsigned)vbbm[1]);
                        err_printed++;
                    }
                }
            }
            cli_printf(out, ctx,
                       "Scrub%s [%lu..%lu]: bad=%lu fake_matched=%lu skipped=%lu erased=%lu erase_err=%lu verify_fail=%lu\n",
                       do_erase ? "" : " (DRY-RUN)",
                       (unsigned long)s_blk, (unsigned long)e_blk,
                       (unsigned long)bad_total, (unsigned long)matched, (unsigned long)skipped,
                       (unsigned long)erased, (unsigned long)erase_err, (unsigned long)verify_fail);
            if (!do_erase) {
                cli_printf(out, ctx, "Dry-run only. To erase matched fake bad blocks, run: nand scrub_fake_bb YES\n");
            } else {
                cli_printf(out, ctx, "Scrub complete. Run 'nand format YES' next to rebuild DHARA & FATFS.\n");
            }
            return;
        }
        if (argc >= 2 && strcmp(argv[1], "format") == 0) {
            if (argc < 3 || strcmp(argv[2], "YES") != 0) {
                cli_printf(out, ctx,
                           "Refusing to erase SPI-NAND data partition without explicit confirmation.\n"
                           "All user assets on 1: will be erased. Run: nand format YES\n");
                return;
            }
            int frc = vfs_storage_format_nand_force();
            cli_printf(out, ctx, "SPI-NAND explicit format rc=%d (%s)\n",
                       frc, frc == 0 ? "OK" : "FAIL");
            return;
        }
        if (argc >= 2 && strcmp(argv[1], "scan") == 0) {
            uint32_t s_blk = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 0U;
            uint32_t e_blk = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 0) : (ni->num_blocks - 1U);
            if (s_blk >= ni->num_blocks) s_blk = ni->num_blocks - 1U;
            if (e_blk >= ni->num_blocks) e_blk = ni->num_blocks - 1U;
            if (e_blk < s_blk) e_blk = s_blk;

            nand_dhara_dev_t *nd = vfs_get_nand_dhara();
            if (nd && nd->initialized) {
                const struct dhara_journal *j = &nd->map.journal;
                uint32_t ppb = nd->ops.pages_per_block ? nd->ops.pages_per_block : 64U;
                cli_printf(out, ctx,
                           "DHARA: resumed=%d start=%lu num=%lu cap=%lu used=%lu epoch=%u flags=0x%02x\n"
                           "  head=%lu(phys_blk=%lu) tail=%lu(phys_blk=%lu) tail_sync=%lu root=%lu bb_cur=%lu bb_last=%lu\n",
                           nd->resumed ? 1 : 0,
                           (unsigned long)nd->ops.start_block,
                           (unsigned long)nd->ops.num_blocks,
                           (unsigned long)dhara_map_capacity(&nd->map),
                           (unsigned long)dhara_map_size(&nd->map),
                           (unsigned)j->epoch, (unsigned)j->flags,
                           (unsigned long)j->head,
                           (unsigned long)(nd->ops.start_block + (j->head / ppb)),
                           (unsigned long)j->tail,
                           (unsigned long)(nd->ops.start_block + (j->tail / ppb)),
                           (unsigned long)j->tail_sync,
                           (unsigned long)j->root,
                           (unsigned long)j->bb_current,
                           (unsigned long)j->bb_last);
            }

            uint32_t bad_total = 0U, bad_die0 = 0U, bad_die1 = 0U, bad_data = 0U;
            uint32_t bad_rc = 0U, bad_ecc = 0U;
            uint32_t run_start = 0U, run_len = 0U, max_run = 0U, max_run_start = 0U;
            uint32_t runs_printed = 0U, runs_total = 0U;
            int run_rc = 0;
            uint8_t run_bbm[2] = {0xFFU, 0xFFU};

            for (uint32_t blk = s_blk; blk <= e_blk; blk++) {
                uint8_t bbm[2] = {0xFFU, 0xFFU};
                int rc = bsp_spinand_read_oob(blk * ni->pages_per_block, 0U, bbm, 2U);
                bool is_bad = (rc != 0 && rc != -5) || (bbm[0] != 0xFFU);
                if (is_bad) {
                    bad_total++;
                    if (blk < ni->blocks_per_die) bad_die0++;
                    else bad_die1++;
                    if (blk >= EPASS_NAND_DATA_START_BLOCK) bad_data++;
                    if (rc != 0 && rc != -5) bad_rc++;
                    if (rc == -5) bad_ecc++;

                    if (run_len == 0U) {
                        run_start = blk;
                        run_rc = rc;
                        run_bbm[0] = bbm[0];
                        run_bbm[1] = bbm[1];
                    }
                    run_len++;
                    if (run_len > max_run) {
                        max_run = run_len;
                        max_run_start = run_start;
                    }
                } else if (run_len > 0U) {
                    runs_total++;
                    if (runs_printed < 40U) {
                        cli_printf(out, ctx, "  bad %lu..%lu (n=%lu rc=%d bbm=%02x:%02x)\n",
                                   (unsigned long)run_start,
                                   (unsigned long)(run_start + run_len - 1U),
                                   (unsigned long)run_len, run_rc,
                                   (unsigned)run_bbm[0], (unsigned)run_bbm[1]);
                        runs_printed++;
                    }
                    run_len = 0U;
                }
            }
            if (run_len > 0U) {
                runs_total++;
                if (runs_printed < 40U) {
                    cli_printf(out, ctx, "  bad %lu..%lu (n=%lu rc=%d bbm=%02x:%02x)\n",
                               (unsigned long)run_start,
                               (unsigned long)(run_start + run_len - 1U),
                               (unsigned long)run_len, run_rc,
                               (unsigned)run_bbm[0], (unsigned)run_bbm[1]);
                    runs_printed++;
                }
            }
            cli_printf(out, ctx,
                       "Scan [%lu..%lu]: bad=%lu (die0=%lu die1=%lu data=%lu rc_err=%lu ecc=%lu) runs=%lu max_run=%lu@%lu\n",
                       (unsigned long)s_blk, (unsigned long)e_blk,
                       (unsigned long)bad_total, (unsigned long)bad_die0,
                       (unsigned long)bad_die1, (unsigned long)bad_data,
                       (unsigned long)bad_rc, (unsigned long)bad_ecc,
                       (unsigned long)runs_total, (unsigned long)max_run,
                       (unsigned long)max_run_start);
            return;
        }
        if (argc >= 3 && strcmp(argv[1], "oob") == 0) {
            uint32_t page = (uint32_t)strtoul(argv[2], NULL, 0);
            uint32_t blk = page / ni->pages_per_block;
            uint32_t die = ni->has_die_select ? (blk / ni->blocks_per_die) : 0U;
            uint8_t bbm2[2] = {0};
            uint8_t oob[64] = {0};
            uint8_t head[16] = {0};
            uint8_t ecc = 0;
            size_t oob_len = (ni->oob_size <= sizeof(oob)) ? ni->oob_size : sizeof(oob);
            int rc2 = bsp_spinand_read_oob(page, 0U, bbm2, 2U);
            int rc64 = bsp_spinand_read_oob(page, 0U, oob, oob_len);
            int rcp = bsp_spinand_read_page(page, 0U, head, sizeof(head), &ecc);
            cli_printf(out, ctx,
                       "page %lu (blk=%lu die=%lu) bad=%d rc2=%d bbm2=%02x:%02x rc64=%d rcp=%d ecc=0x%02x\n",
                       (unsigned long)page, (unsigned long)blk, (unsigned long)die,
                       bsp_spinand_is_bad_block(blk),
                       rc2, (unsigned)bbm2[0], (unsigned)bbm2[1], rc64, rcp, (unsigned)ecc);
            cli_printf(out, ctx, "  data[0..15]:");
            for (int i = 0; i < 16; i++) {
                cli_printf(out, ctx, " %02x", head[i]);
            }
            cli_printf(out, ctx, "\n  oob[0..31]: ");
            for (size_t i = 0; i < 32U && i < oob_len; i++) {
                cli_printf(out, ctx, " %02x", oob[i]);
            }
            cli_printf(out, ctx, "\n  oob[32..63]:");
            for (size_t i = 32U; i < 64U && i < oob_len; i++) {
                cli_printf(out, ctx, " %02x", oob[i]);
            }
            cli_printf(out, ctx, "\n");
            return;
        }
        if (argc >= 3 && strcmp(argv[1], "read") == 0) {
            uint32_t page = (uint32_t)strtoul(argv[2], NULL, 0);
            uint8_t head[32];
            uint8_t ecc = 0;
            int rc = bsp_spinand_read_page(page, 0, head, sizeof(head), &ecc);
            cli_printf(out, ctx, "page %lu rc=%d ecc=0x%02x:", (unsigned long)page, rc, ecc);
            for (int i = 0; i < 16; i++) {
                cli_printf(out, ctx, " %02x", head[i]);
            }
            cli_printf(out, ctx, "\n");
        }
    } else if (strcmp(argv[0], "ls") == 0) {
        char fpath[128];
        const char *arg_path = (argc >= 2) ? argv[1] : "0:/";
        if (!vfs_resolve_path(arg_path, fpath, sizeof(fpath))) {
            cli_printf(out, ctx, "Invalid path\n");
            return;
        }
        DIR dir;
        FILINFO fno;
        FRESULT fr = f_opendir(&dir, fpath);
        if (fr != FR_OK) {
            cli_printf(out, ctx, "f_opendir(%s) err=%d\n", fpath, (int)fr);
            return;
        }
        cli_printf(out, ctx, "Listing %s:\n", fpath);
        while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            cli_printf(out, ctx, "  %s %10llu %s\n",
                       (fno.fattrib & AM_DIR) ? "<DIR>" : "     ",
                       (unsigned long long)fno.fsize,
                       fno.fname);
        }
        f_closedir(&dir);
    } else if (strcmp(argv[0], "df") == 0) {
        vfs_status_t st;
        vfs_storage_get_status(&st);
        char sd_sz[28], nand_sz[28];
        vfs_format_kib_pair(st.sd_free_kib, st.sd_total_kib, sd_sz, sizeof(sd_sz));
        vfs_format_kib_pair(st.nand_free_kib, st.nand_total_kib, nand_sz, sizeof(nand_sz));
        cli_printf(out, ctx,
                   "Storage: SD=%s (%s free)  NAND=%s (%s free, ro=%d)\n",
                   st.sd_mounted ? "mounted" : "no", sd_sz,
                   st.nand_mounted ? "mounted" : "no", nand_sz,
                   st.nand_read_only ? 1 : 0);
    } else if (strcmp(argv[0], "syscfg") == 0) {
        syscfg_data_t *c = vfs_get_syscfg();
        if (argc >= 4 && strcmp(argv[1], "set") == 0) {
            if (strcmp(argv[2], "brightness") == 0) {
                c->brightness = (int32_t)strtol(argv[3], NULL, 10);
            } else if (strcmp(argv[2], "cpu_mhz") == 0) {
                c->cpu_mhz = (uint32_t)strtoul(argv[3], NULL, 10);
            } else if (strcmp(argv[2], "screen") == 0) {
                if (strcmp(argv[3], "laowu") == 0) c->screen_type = EPASS_SCREEN_LAOWU;
                else if (strcmp(argv[3], "hsd") == 0) c->screen_type = EPASS_SCREEN_HSD;
                else if (strcmp(argv[3], "boe") == 0) c->screen_type = EPASS_SCREEN_BOE;
                else if (strcmp(argv[3], "hg4274") == 0 || strcmp(argv[3], "hg4274_fix") == 0) c->screen_type = EPASS_SCREEN_HG4274;
                else if (strcmp(argv[3], "lcd10") == 0 || strcmp(argv[3], "ssd2828") == 0) c->screen_type = EPASS_SCREEN_LCD10_SSD2828;
                else c->screen_type = syscfg_sanitize_screen((uint32_t)strtoul(argv[3], NULL, 10));
                c->swap_br = syscfg_default_swap_br(c->screen_type);
            } else if (strcmp(argv[2], "rev") == 0) {
                if (strcmp(argv[3], "b0.1") == 0 || strcmp(argv[3], "B0.1") == 0) c->board_rev = EPASS_BOARD_REV_B0_1;
                else c->board_rev = (uint32_t)strtoul(argv[3], NULL, 10);
            } else if (strcmp(argv[2], "swap_br") == 0) {
                c->swap_br = (uint32_t)strtoul(argv[3], NULL, 10) ? 1U : 0U;
            } else if (strcmp(argv[2], "usb") == 0 || strcmp(argv[2], "usb_mode") == 0) {
                if (strcmp(argv[3], "mtp") == 0) c->usb_mode = 0U;
                else if (strcmp(argv[3], "cdc") == 0 || strcmp(argv[3], "serial") == 0) c->usb_mode = 1U;
                else if (strcmp(argv[3], "rndis") == 0) c->usb_mode = 2U;
                else if (strcmp(argv[3], "none") == 0) c->usb_mode = 3U;
                else if (strcmp(argv[3], "msc") == 0) c->usb_mode = 4U;
                else if (strcmp(argv[3], "epm") == 0 || strcmp(argv[3], "epass") == 0) c->usb_mode = 5U;
                else c->usb_mode = (uint32_t)strtoul(argv[3], NULL, 10);
            } else if (strcmp(argv[2], "boot_app") == 0 || strcmp(argv[2], "bootapp") == 0) {
                uint8_t ba = EPASS_BOOT_APP_NONE;
                if (syscfg_parse_boot_app(argv[3], &ba)) {
                    c->boot_app = ba;
                } else {
                    cli_printf(out, ctx, "Invalid boot_app '%s' (use: none|bambu_panel|usb_cast)\n", argv[3]);
                }
            }
        } else if (argc >= 2 && strcmp(argv[1], "save") == 0) {
            int rc = vfs_save_syscfg();
            cli_printf(out, ctx, "syscfg save rc=%d seq=%lu\n", rc, (unsigned long)c->seq);
            return;
        }
        cli_printf(out, ctx,
                   "SysCfg seq=%lu rev=%s screen=%s swap_br=%lu cpu=%luMHz bright=%ld usb=%lu onboard=%u boot_app=%s\n",
                   (unsigned long)c->seq, syscfg_board_rev_name(c->board_rev),
                   syscfg_screen_name(c->screen_type), (unsigned long)c->swap_br,
                   (unsigned long)c->cpu_mhz, (long)c->brightness, (unsigned long)c->usb_mode,
                   (unsigned)c->onboarding_done, syscfg_boot_app_name(c->boot_app));
    } else if (strcmp(argv[0], "disp") == 0) {
        static uint16_t *s_test_fb = NULL;
        syscfg_data_t *c = vfs_get_syscfg();
        if (s_test_fb == NULL) {
            s_test_fb = (uint16_t *)bsp_dma_pool_alloc(DISP_SAFE_WIDTH * DISP_SAFE_HEIGHT * 2U, 64U);
            if (!s_test_fb) {
                cli_printf(out, ctx, "DMA pool OOM for framebuffer\n");
                return;
            }
            bsp_disp_draw_test_pattern(s_test_fb, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT);
        }
        if (argc < 2 || strcmp(argv[1], "init") == 0 || strcmp(argv[1], "test") == 0) {
            uint32_t rev = c->board_rev;
            uint32_t scr = c->screen_type;
            bool swap = (c->swap_br != 0U);
            if (argc >= 3 && strcmp(argv[2], "boe") == 0) {
                scr = EPASS_SCREEN_BOE;
                swap = (syscfg_default_swap_br(scr) != 0U);
            } else if (argc >= 3 && strcmp(argv[2], "hsd") == 0) {
                scr = EPASS_SCREEN_HSD;
                swap = (syscfg_default_swap_br(scr) != 0U);
            } else if (argc >= 3 && strcmp(argv[2], "laowu") == 0) {
                scr = EPASS_SCREEN_LAOWU;
                swap = (syscfg_default_swap_br(scr) != 0U);
            } else if (argc >= 3 && (strcmp(argv[2], "hg4274") == 0 || strcmp(argv[2], "hg4274_fix") == 0)) {
                scr = EPASS_SCREEN_HG4274;
                swap = (syscfg_default_swap_br(scr) != 0U);
            } else if (argc >= 3 && (strcmp(argv[2], "lcd10") == 0 || strcmp(argv[2], "ssd2828") == 0)) {
                scr = EPASS_SCREEN_LCD10_SSD2828;
                swap = (syscfg_default_swap_br(scr) != 0U);
            }
            bsp_disp_init(rev, scr, swap);
            bsp_disp_layer_config(2, 2, DISP_FMT_RGB565,
                                  DISP_SAFE_OFFSET_X, 0, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT,
                                  DISP_SAFE_WIDTH * 2U, s_test_fb, 255, false);
            bsp_disp_layer_enable(2, true);
            bsp_disp_commit();
            bsp_pwm0_set_backlight(196);
            uint32_t v0 = bsp_disp_get_vsync_count();
            vTaskDelay(pdMS_TO_TICKS(1000));
            uint32_t v1 = bsp_disp_get_vsync_count();
            cli_printf(out, ctx, "Display ON: screen=%s rev=%s swap_br=%d vsync=%lu Hz fb=0x%08lx bl=%u\n",
                       syscfg_screen_name(scr), syscfg_board_rev_name(rev), swap ? 1 : 0,
                       (unsigned long)(v1 - v0), (unsigned long)(uintptr_t)s_test_fb,
                       (unsigned int)bsp_pwm0_get_backlight());
        } else if (strcmp(argv[1], "swap") == 0 && argc >= 3) {
            bool sw = (atoi(argv[2]) != 0);
            bsp_disp_set_swap_br(sw);
            cli_printf(out, ctx, "TCON0 swap_br=%d\n", sw ? 1 : 0);
        } else if (strcmp(argv[1], "frm") == 0 && argc >= 3) {
            uint32_t v = 0UL;
            if (strcmp(argv[2], "565") == 0) v = BIT(31) | BIT(6) | BIT(4);
            else if (strcmp(argv[2], "666") == 0) v = BIT(31);
            REG32(SUNIV_TCON_BASE + 0x10) = v;
            cli_printf(out, ctx, "TCON_FRM_CTL=0x%08lx\n", (unsigned long)v);
        } else if (strcmp(argv[1], "pol") == 0) {
            if (argc < 3) {
                cli_printf(out, ctx, "TCON0_IO_POL=0x%08lx\n",
                           (unsigned long)bsp_disp_get_io_pol());
            } else {
                uint32_t v;
                if (strcmp(argv[2], "p0") == 0) {
                    v = 0x00000000UL;
                } else if (strcmp(argv[2], "negedge") == 0) {
                    v = 0x04000000UL; /* BIT(26) */
                } else if (strcmp(argv[2], "p1") == 0) {
                    v = 0x10000000UL; /* 1 << 28 */
                } else if (strcmp(argv[2], "p2") == 0) {
                    v = 0x20000000UL; /* 2 << 28 */
                } else {
                    v = (uint32_t)strtoul(argv[2], NULL, 0);
                }
                bsp_disp_set_io_pol(v);
                cli_printf(out, ctx, "TCON0_IO_POL=0x%08lx\n",
                           (unsigned long)bsp_disp_get_io_pol());
            }
        } else if (strcmp(argv[1], "drv") == 0) {
            if (argc < 3) {
                cli_printf(out, ctx, "PIO_PD: DRV0=0x%08lx DRV1=0x%08lx (usage: disp drv <0..3>)\n",
                           (unsigned long)REG32(SUNIV_PIO_BASE + 0x80),
                           (unsigned long)REG32(SUNIV_PIO_BASE + 0x84));
            } else {
                uint32_t lvl = (uint32_t)strtoul(argv[2], NULL, 0);
                if (lvl > 3U) lvl = 3U;
                bsp_disp_set_lcd_drv(lvl);
                cli_printf(out, ctx, "PIO_PD drv=%lu: DRV0=0x%08lx DRV1=0x%08lx\n",
                           (unsigned long)lvl,
                           (unsigned long)REG32(SUNIV_PIO_BASE + 0x80),
                           (unsigned long)REG32(SUNIV_PIO_BASE + 0x84));
            }
        } else if (strcmp(argv[1], "g6cmd") == 0) {
            if (argc < 3) {
                cli_printf(out, ctx, "Usage: disp g6cmd <cmd_hex> [d0_hex ... max 16 bytes]\n");
            } else {
                uint8_t cmd = (uint8_t)strtoul(argv[2], NULL, 16);
                uint8_t data[16];
                size_t n = 0;
                for (int i = 3; i < argc && n < sizeof(data); i++) {
                    data[n++] = (uint8_t)strtoul(argv[i], NULL, 16);
                }
                bsp_disp_hg4274_send_cmd(c->board_rev, cmd, (n > 0U) ? data : NULL, n);
                cli_printf(out, ctx, "HG4274 sent cmd=0x%02x len=%u (rev=%s)\n",
                           (unsigned int)cmd, (unsigned int)n,
                           syscfg_board_rev_name(c->board_rev));
            }
        } else if (strcmp(argv[1], "dump") == 0) {
            cli_printf(out, ctx,
                "CCU: PLL_CPU=%08lx PLL_VID=%08lx PLL_DDR=%08lx PLL_PER=%08lx AHB=%08lx DEBE=%08lx LCD=%08lx\n",
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x000),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x010),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x020),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x028),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x054),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x104),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x118));
            cli_printf(out, ctx,
                "TCON: GCTL=%08lx CTL=%08lx DCLK=%08lx B0=%08lx B1=%08lx B2=%08lx B3=%08lx POL=%08lx FRM=%08lx\n",
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x00),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x40),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x44),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x48),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x4C),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x50),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x54),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x88),
                (unsigned long)REG32(SUNIV_TCON_BASE + 0x10));
            cli_printf(out, ctx,
                "DEBE: MOD=%08lx BUF=%08lx DIS=%08lx L0SZ=%08lx L2SZ=%08lx L0LW=%08lx L2LW=%08lx A0_0=%08lx A0_2=%08lx A1_2=%08lx\n",
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x800),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x870),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x808),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x810),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x818),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x840),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x848),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x890),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x898),
                (unsigned long)REG32(SUNIV_DEBE_BASE + 0x8A8));
            cli_printf(out, ctx,
                "PIO_PD: DRV0=%08lx DRV1=%08lx | DEFE_CLK=%08lx\n",
                (unsigned long)REG32(SUNIV_PIO_BASE + 0x6C + 0x14),
                (unsigned long)REG32(SUNIV_PIO_BASE + 0x6C + 0x18),
                (unsigned long)REG32(SUNIV_CCU_BASE + 0x10C));
            if (c->screen_type == EPASS_SCREEN_LCD10_SSD2828) {
                cli_printf(out, ctx,
                    "SSD2828: B0=%04x B1=%04x B2=%04x B3=%04x B4=%04x B5=%04x B6=%04x B7=%04x BA=%04x DE=%04x\n",
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB0),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB1),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB2),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB3),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB4),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB5),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB6),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xB7),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xBA),
                    (unsigned)bsp_disp_ssd2828_read_reg(0xDE));
            }
            cli_printf(out, ctx,
                "DRAMC QoS: DEBE=%08lx DEFE=%08lx VE=%08lx | DEFE EN=%08lx FRM=%08lx\n",
                (unsigned long)REG32(SUNIV_DRAMC_BASE + 0x118),
                (unsigned long)REG32(SUNIV_DRAMC_BASE + 0x11C),
                (unsigned long)REG32(SUNIV_DRAMC_BASE + 0x120),
                (unsigned long)REG32(SUNIV_DEFE_BASE + 0x000),
                (unsigned long)REG32(SUNIV_DEFE_BASE + 0x004));
        } else if (strcmp(argv[1], "testfull") == 0) {
            int lay = (argc >= 3) ? atoi(argv[2]) : 0;
            uint32_t sw = DISP_SAFE_WIDTH, sh = DISP_SAFE_HEIGHT;
            bsp_disp_get_safe_size(&sw, &sh);
            extern uint32_t *ui_host_get_scanout_fb(void);
            uint16_t *fb = (uint16_t *)ui_host_get_scanout_fb();
            if (fb) {
                bsp_disp_draw_test_pattern(fb, sw, sh);
                bsp_disp_layer_enable(0, false);
                bsp_disp_layer_enable(1, false);
                bsp_disp_layer_enable(2, false);
                bsp_disp_layer_config(lay, (lay == 0) ? 0 : 2, DISP_FMT_RGB565,
                                      0U, 0U, sw, sh, sw * 2U, fb, 255U, false);
                bsp_disp_layer_enable(lay, true);
                bsp_disp_commit();
                cli_printf(out, ctx, "testfull %lux%lu RGB565 on layer=%d OK\n",
                           (unsigned long)sw, (unsigned long)sh, lay);
            }
        } else if (strcmp(argv[1], "stat") == 0) {
            uint32_t v0 = bsp_disp_get_vsync_count();
            vTaskDelay(pdMS_TO_TICKS(500));
            uint32_t v1 = bsp_disp_get_vsync_count();
            cli_printf(out, ctx, "VSync=%lu (~%lu Hz) DMA used=%u/%u KiB\n",
                       (unsigned long)v1, (unsigned long)((v1 - v0) * 2U),
                       (unsigned int)(bsp_dma_pool_used() / 1024U),
                       (unsigned int)(bsp_dma_pool_total() / 1024U));
        }
    } else if (strcmp(argv[0], "bl") == 0) {
        if (argc < 2) {
            cli_printf(out, ctx, "Backlight=%u/255\n", (unsigned int)bsp_pwm0_get_backlight());
        } else {
            uint32_t v = (uint32_t)strtoul(argv[1], NULL, 10);
            if (v > 255U) v = 255U;
            bsp_pwm0_set_backlight((uint8_t)v);
            cli_printf(out, ctx, "Backlight=%u/255\n", (unsigned int)v);
        }
    } else if (strcmp(argv[0], "adc") == 0) {
        syscfg_data_t *c = vfs_get_syscfg();
        uint32_t raw = bsp_lradc_read_raw();
        uint32_t mv = bsp_lradc_read_mv();
        epass_key_t k = bsp_lradc_poll_key(c->board_rev);
        int bat = bsp_gpadc_read_battery_raw();
        cli_printf(out, ctx, "LRADC raw=%lu (%lu mV) key=%s (rev=%s) | GPADC bat_raw=%d\n",
                   (unsigned long)raw, (unsigned long)mv, bsp_key_name(k),
                   syscfg_board_rev_name(c->board_rev), bat);
    } else if (strcmp(argv[0], "ui") == 0) {
        if (argc < 2 || strcmp(argv[1], "status") == 0) {
            ui_host_print_status();
        } else if (strcmp(argv[1], "start") == 0) {
            int rc = ui_host_start();
            cli_printf(out, ctx, "UI start rc=%d\n", rc);
        } else if (strcmp(argv[1], "scr") == 0 && argc >= 3) {
            ui_host_show_screen(argv[2]);
            cli_printf(out, ctx, "UI switch -> %s\n", argv[2]);
        } else if (strcmp(argv[1], "key") == 0 && argc >= 3) {
            if (fido_security_lock_is_active()) {
                cli_printf(out, ctx, "[fido] blocked in hardware security mode\n");
                return;
            }
            ui_host_inject_key(argv[2]);
            cli_printf(out, ctx, "UI key -> %s\n", argv[2]);
        } else if (strcmp(argv[1], "warn") == 0) {
            ui_warning(UI_WARNING_NO_ASSETS);
            cli_printf(out, ctx, "UI warning -> NO_ASSETS\n");
        } else if (strcmp(argv[1], "theme") == 0) {
            extern void ui_theme_refresh_list(void);
            extern int ui_theme_find_by_id(const char *id);
            extern int ui_backend_theme_get(void);
            extern void ui_backend_theme_set(int id);
            extern int ui_theme_count(void);
            extern const char *ui_theme_id(int id);
            extern const char *ui_theme_name(int id);
            ui_theme_refresh_list();
            int cnt = ui_theme_count();
            if (argc >= 3) {
                if (strcmp(argv[2], "list") == 0) {
                    int cur = ui_backend_theme_get();
                    for (int i = 0; i < cnt; i++) {
                        cli_printf(out, ctx, "  %c [%d] %s (%s)\n",
                                   (i == cur) ? '*' : ' ', i, ui_theme_id(i), ui_theme_name(i));
                    }
                } else {
                    int tid = -1;
                    bool is_num = (argv[2][0] != '\0');
                    for (const char *p = argv[2]; *p; p++) {
                        if (!isdigit((unsigned char)*p)) { is_num = false; break; }
                    }
                    if (is_num) {
                        tid = atoi(argv[2]);
                    } else {
                        tid = ui_theme_find_by_id(argv[2]);
                    }
                    if (tid < 0 || tid >= cnt) {
                        cli_printf(out, ctx, "Invalid theme '%s' (valid: 0..%d or installed id; run 'ui theme list')\n",
                                   argv[2], cnt - 1);
                    } else {
                        ui_backend_theme_set(tid);
                        cli_printf(out, ctx, "UI theme -> %d (%s: %s)\n", tid, ui_theme_id(tid), ui_theme_name(tid));
                    }
                }
            } else {
                int cur = ui_backend_theme_get();
                cli_printf(out, ctx, "UI theme: %d (%s: %s) [0..%d]\n",
                           cur, ui_theme_id(cur), ui_theme_name(cur), cnt - 1);
            }
        } else if (strcmp(argv[1], "launch_anim") == 0) {
            if (fido_security_lock_is_active()) {
                cli_printf(out, ctx, "[fido] blocked in hardware security mode\n");
                return;
            }
            extern void ui_theme_refresh_list(void);
            extern int ui_theme_find_by_id(const char *id);
            extern int ui_backend_theme_get(void);
            extern int ui_theme_count(void);
            extern const char *ui_theme_id(int id);
            extern void epass_play_theme_launch_anim_by_id(const char *theme_id);
            ui_theme_refresh_list();
            int cnt = ui_theme_count();
            const char *target_tid = NULL;
            int resolved_idx = -1;
            if (argc >= 3) {
                bool is_num = (argv[2][0] != '\0');
                for (const char *p = argv[2]; *p; p++) {
                    if (!isdigit((unsigned char)*p)) { is_num = false; break; }
                }
                if (is_num) {
                    int idx = atoi(argv[2]);
                    if (idx >= 0 && idx < cnt) {
                        resolved_idx = idx;
                        target_tid = ui_theme_id(idx);
                    }
                } else {
                    int idx = ui_theme_find_by_id(argv[2]);
                    if (idx >= 0) {
                        resolved_idx = idx;
                        target_tid = ui_theme_id(idx);
                    } else if (syscfg_is_valid_theme_id(argv[2])) {
                        target_tid = argv[2];
                    }
                }
            } else {
                resolved_idx = ui_backend_theme_get();
                target_tid = ui_theme_id(resolved_idx);
            }
            if (!target_tid || !target_tid[0]) {
                cli_printf(out, ctx, "Invalid theme '%s' (valid: 0..%d or theme id)\n",
                           (argc >= 3) ? argv[2] : "", cnt - 1);
            } else {
                cli_printf(out, ctx, "UI launch_anim -> %d (%s)\n", resolved_idx, target_tid);
                epass_play_theme_launch_anim_by_id(target_tid);
            }
        } else {
            cli_printf(out, ctx, "Usage: ui [start|status|scr <main|op|sys|sys2|set|app|file|img|shell|hide>|key <left|right|enter|esc|end>|warn|theme [list|<id|idx>]|launch_anim [<id|idx>]]\n");
        }
    } else if (strcmp(argv[0], "prts") == 0) {
#ifdef EPASS_BIGSCREEN_LITE
        cli_printf(out, ctx, "PRTS disabled in EPASS_BIGSCREEN_LITE build\n");
#else
        if (argc < 2 || strcmp(argv[1], "status") == 0) {
            const char *op_name = (g_prts.operator_index >= 0 && g_prts.operator_index < g_prts.operator_count &&
                                   g_prts.operators[g_prts.operator_index])
                ? g_prts.operators[g_prts.operator_index]->operator_name : "-";
            cli_printf(out, ctx,
                       "PRTS: state=%d ops=%d cur=%d (%s) fallback=%d | mp_status=%d in_flight=%d dur=%luus frames=%lu\n",
                       (int)g_prts.state, g_prts.operator_count, g_prts.operator_index, op_name,
                       g_prts.using_fallback ? 1 : 0,
                       (int)mediaplayer_get_status(&g_mediaplayer),
                       g_mediaplayer.items_in_flight,
                       (unsigned long)g_mediaplayer.frame_duration_us,
                       (unsigned long)mediaplayer_get_presented_frames(&g_mediaplayer));
            uint32_t defe_a0 = REG32(SUNIV_DEFE_BASE + 0x020);
            uint32_t ymin = 255U, ymax = 0U, ynonblk = 0U;
            uintptr_t pool_base = bsp_dma_pool_base();
            size_t pool_total = bsp_dma_pool_total();
            uintptr_t y_va = 0x80000000UL + (uintptr_t)defe_a0;
            const uint32_t sample_bytes = 360U * 640U;
            if (defe_a0 != 0U &&
                pool_total > sample_bytes &&
                y_va >= pool_base &&
                (y_va - pool_base) <= (pool_total - sample_bytes)) {
                const uint8_t *yb = (const uint8_t *)y_va;
                for (uint32_t i = 0; i < sample_bytes; i += 64U) {
                    uint8_t v = yb[i];
                    if (v < ymin) ymin = v;
                    if (v > ymax) ymax = v;
                    if (v > 0x18U) ynonblk++;
                }
            }
            cli_printf(out, ctx,
                       "DISP: MOD=0x%08lX ATT0=[0x%08lX 0x%08lX 0x%08lX] DEFE_EN=0x%lX FRM=0x%lX A0=0x%08lX Y=[%lu..%lu >24:%lu]\n",
                       (unsigned long)REG32(SUNIV_DEBE_BASE + 0x800),
                       (unsigned long)REG32(SUNIV_DEBE_BASE + 0x890),
                       (unsigned long)REG32(SUNIV_DEBE_BASE + 0x894),
                       (unsigned long)REG32(SUNIV_DEBE_BASE + 0x898),
                       (unsigned long)REG32(SUNIV_DEFE_BASE + 0x000),
                       (unsigned long)REG32(SUNIV_DEFE_BASE + 0x004),
                       (unsigned long)defe_a0,
                       (unsigned long)ymin, (unsigned long)ymax, (unsigned long)ynonblk);
        } else if (strcmp(argv[1], "op") == 0 && argc >= 3) {
            int idx = atoi(argv[2]);
            prts_request_set_operator(&g_prts, idx);
            cli_printf(out, ctx, "PRTS switch -> op %d\n", idx);
        } else if (strcmp(argv[1], "reload") == 0) {
            (void)vfs_storage_sync_nand();
            vfs_status_t vst;
            vfs_storage_get_status(&vst);
            int rc = ui_host_reload_catalog(vst.sd_mounted);
            /* Wait up to 3s for prts_tick_thread to finish scanning so host sees updated count */
            if (rc == 0 && !atomic_load(&g_prts.reload_suppressed)) {
                for (int w = 0; w < 120; w++) {
                    vTaskDelay(pdMS_TO_TICKS(25));
                    if (!atomic_load(&g_prts.reload_requested) &&
                        !atomic_load(&g_prts.is_auto_switch_blocked)) {
                        break;
                    }
                }
            }
            cli_printf(out, ctx, "PRTS reload rc=%d ops=%d\n", rc, g_prts.operator_count);
        } else {
            cli_printf(out, ctx, "Usage: prts [status|op <idx>|reload]\n");
        }
#endif
    } else if (strcmp(argv[0], "vdec") == 0) {
        if (argc >= 2 && strcmp(argv[1], "park") == 0) {
            bsp_disp_video_enable(false);
            cli_printf(out, ctx, "DEFE video layer parked/disabled\n");
        } else {
#ifdef EPASS_BIGSCREEN_LITE
            cli_printf(out, ctx, "vdec MP4 file playback disabled in EPASS_BIGSCREEN_LITE build\n");
#else
            const char *path = (argc >= 3) ? argv[2] : "A:/root/res/fallback/loop_1.mp4";
            uint32_t loops = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 10) : 2U;
            if (loops == 0U) loops = 1U;

            struct mp4_demux m;
            if (mp4_open(&m, path) != 0) {
                cli_printf(out, ctx, "mp4_open failed: %s\n", path);
                return;
            }
            if (m.codec != MP4_CODEC_H264) {
                cli_printf(out, ctx, "unsupported codec %d\n", (int)m.codec);
                mp4_close(&m);
                return;
            }

            struct h264_parser *parser = (struct h264_parser *)calloc(1, sizeof(*parser));
            struct h264_dpb *dpb = (struct h264_dpb *)calloc(1, sizeof(*dpb));
            bsp_cedrus_session_t *sess = (bsp_cedrus_session_t *)calloc(1, sizeof(*sess));
            if (!parser || !dpb || !sess) {
                cli_printf(out, ctx, "vdec: OOM\n");
                free(parser); free(dpb); free(sess); mp4_close(&m);
                return;
            }

            h264_parser_init(parser);
            if (m.extradata_size &&
                h264_parser_parse_avcc(parser, m.extradata, m.extradata_size) != 0) {
                cli_printf(out, ctx, "avcC parse failed\n");
                free(parser); free(dpb); free(sess); mp4_close(&m);
                return;
            }

            const struct h264_sps *sps = h264_parser_get_sps(parser, 0);
            int max_ref = (sps && sps->max_num_ref_frames) ? sps->max_num_ref_frames : 2;
            int reorder = (sps && sps->vui_reorder_valid) ? sps->vui_max_num_reorder_frames : max_ref;
            int cap_count = max_ref + reorder + 3;
            if (cap_count < 6) cap_count = 6;
            if (cap_count > 16) cap_count = 16;

            if (bsp_cedrus_session_open(sess, m.width, m.height, (uint32_t)cap_count, m.max_sample_size) != 0) {
                cli_printf(out, ctx, "cedrus session open failed\n");
                free(parser); free(dpb); free(sess); mp4_close(&m);
                return;
            }

            uint32_t dur_us = m.frame_duration_us ? m.frame_duration_us : 33333U;
            cli_printf(out, ctx, "vdec: playing %s (%ux%u samples=%u dur=%luus cap=%d loops=%lu)\n",
                       path, m.width, m.height, m.samples_count, (unsigned long)dur_us, cap_count, (unsigned long)loops);

            uint32_t total_dec = 0, total_err = 0;
            uint64_t sum_ve_us = 0, max_ve_us = 0;
            int on_screen_slot = -1;

            for (uint32_t lp = 0; lp < loops && total_err == 0U; lp++) {
                int max_fnum = sps ? (1 << (sps->log2_max_frame_num_minus4 + 4)) : 16;
                h264_dpb_init(dpb, cap_count, max_ref, max_fnum, reorder);
                on_screen_slot = -1;

                for (unsigned int si = 0; si < m.samples_count; si++) {
                    const uint8_t *au = NULL;
                    uint32_t au_sz = 0;
                    if (mp4_read_sample(&m, si, &au, &au_sz) != MP4_OK || !au) {
                        total_err++;
                        break;
                    }

                    unsigned int cursor = 0;
                    struct nalu n, vcl = {0};
                    struct h264_slice_hdr hdr;
                    struct h264_poc poc;
                    bool have_hdr = false;

                    while (nalu_next_length_prefixed(au, au_sz, m.nal_length_size, &cursor, &n)) {
                        unsigned int t = nalu_h264_type(&n);
                        if (t == H264_NAL_SPS || t == H264_NAL_PPS) {
                            h264_parser_parse_param_nal(parser, &n);
                        } else if ((t == H264_NAL_SLICE || t == H264_NAL_IDR) && !have_hdr) {
                            if (h264_parser_parse_slice(parser, &n, &hdr) == 0) {
                                h264_parser_compute_poc(parser, &hdr, &poc);
                                vcl = n;
                                have_hdr = true;
                            }
                        }
                    }

                    if (!have_hdr) {
                        continue;
                    }

                    struct vdec_h264_ctrls ctrls;
                    uint64_t ts = 0;
                    if (h264_parser_fill_controls(parser, &hdr, &poc, &ctrls) != 0) {
                        total_err++;
                        break;
                    }

                    int slot = h264_dpb_begin_frame(dpb, &hdr, &poc, &ts, &ctrls);
                    if (slot < 0) {
                        total_err++;
                        break;
                    }

                    uint64_t t0 = bsp_timer_get_us64();
                    int drc = bsp_cedrus_h264_decode_slice(sess, slot, ts, vcl.data, vcl.size, &ctrls, true);
                    uint64_t dt = bsp_timer_get_us64() - t0;

                    if (drc != 0) {
                        h264_dpb_abort_frame(dpb);
                        total_err++;
                        break;
                    }
                    h264_dpb_end_frame(dpb, &hdr);
                    total_dec++;
                    sum_ve_us += dt;
                    if (dt > max_ve_us) max_ve_us = dt;

                    int out_slot;
                    uint32_t dst_w = (m.width == DISP_PANEL_WIDTH) ? DISP_PANEL_WIDTH : DISP_SAFE_WIDTH;
                    uint32_t dst_x = (dst_w == DISP_PANEL_WIDTH) ? 0U : DISP_SAFE_OFFSET_X;
                    while ((out_slot = h264_dpb_next_output(dpb, false)) >= 0) {
                        const uint8_t *y = (const uint8_t *)sess->cap_bufs[out_slot];
                        bsp_disp_video_set_fb(m.width, m.height,
                                              dst_x, 0,
                                              dst_w, DISP_SAFE_HEIGHT,
                                              sess->cap_stride,
                                              y, y + sess->cap_uv_offset);
                        h264_dpb_set_on_screen(dpb, out_slot, true);
                        h264_dpb_mark_displayed(dpb, out_slot);
                        (void)bsp_disp_wait_vsync(40U);
                        if (on_screen_slot >= 0 && on_screen_slot != out_slot) {
                            h264_dpb_set_on_screen(dpb, on_screen_slot, false);
                        }
                        on_screen_slot = out_slot;
                        vTaskDelay(pdMS_TO_TICKS(dur_us / 1000U));
                    }
                }

                int out_slot;
                uint32_t dst_w = (m.width == DISP_PANEL_WIDTH) ? DISP_PANEL_WIDTH : DISP_SAFE_WIDTH;
                uint32_t dst_x = (dst_w == DISP_PANEL_WIDTH) ? 0U : DISP_SAFE_OFFSET_X;
                while ((out_slot = h264_dpb_next_output(dpb, true)) >= 0) {
                    const uint8_t *y = (const uint8_t *)sess->cap_bufs[out_slot];
                    bsp_disp_video_set_fb(m.width, m.height,
                                          dst_x, 0,
                                          dst_w, DISP_SAFE_HEIGHT,
                                          sess->cap_stride,
                                          y, y + sess->cap_uv_offset);
                    h264_dpb_set_on_screen(dpb, out_slot, true);
                    h264_dpb_mark_displayed(dpb, out_slot);
                    (void)bsp_disp_wait_vsync(40U);
                    if (on_screen_slot >= 0 && on_screen_slot != out_slot) {
                        h264_dpb_set_on_screen(dpb, on_screen_slot, false);
                    }
                    on_screen_slot = out_slot;
                    vTaskDelay(pdMS_TO_TICKS(dur_us / 1000U));
                }
            }

            /* Restore black Layer 0 before freeing Cedrus DMA pool buffers */
            bsp_disp_video_enable(false);
            bsp_disp_layer_enable(DRM_WARPPER_LAYER_VIDEO, true);
            bsp_disp_commit();

            cli_printf(out, ctx, "vdec done: decoded=%lu err=%lu avg_ve=%llu us max_ve=%llu us dma_used=%u KiB\n",
                       (unsigned long)total_dec, (unsigned long)total_err,
                       total_dec ? (unsigned long long)(sum_ve_us / total_dec) : 0ULL,
                       (unsigned long long)max_ve_us,
                       (unsigned)(bsp_dma_pool_used() / 1024U));

            bsp_cedrus_session_close(sess);
            free(sess);
            free(dpb);
            free(parser);
            mp4_close(&m);
#endif
        }
    } else if (strcmp(argv[0], "usb") == 0) {
        if (argc >= 3 && strcmp(argv[1], "mode") == 0) {
            usb_svc_mode_t m = USB_SVC_MODE_MTP;
            if (strcmp(argv[2], "epm") == 0 || strcmp(argv[2], "epass") == 0) {
                m = USB_SVC_MODE_EPASS;
            } else if (strcmp(argv[2], "mtp") == 0) {
                m = USB_SVC_MODE_MTP;
            } else if (strcmp(argv[2], "cdc") == 0 || strcmp(argv[2], "serial") == 0) {
                m = USB_SVC_MODE_SERIAL;
            } else if (strcmp(argv[2], "rndis") == 0) {
                m = USB_SVC_MODE_RNDIS;
            } else if (strcmp(argv[2], "msc") == 0) {
                m = USB_SVC_MODE_MSC;
            } else if (strcmp(argv[2], "none") == 0 || strcmp(argv[2], "off") == 0) {
                m = USB_SVC_MODE_NONE;
            } else {
                cli_printf(out, ctx, "Unknown USB mode '%s' (epm|mtp|cdc|rndis|msc|none)\n", argv[2]);
                return;
            }
            int rc = usb_service_set_mode_async(m, 200U);
            cli_printf(out, ctx, "USB mode -> %s (rc=%d)\n", usb_service_mode_name(m), rc);
        } else {
            cli_printf(out, ctx, "USB: mode=%s configured=%d serial=%s\n",
                       usb_service_mode_name(usb_service_get_mode()),
                       usb_service_is_configured() ? 1 : 0,
                       usb_service_get_serial());
        }
    } else if (strcmp(argv[0], "net") == 0) {
        char sbuf[256];
        net_service_format_summary(sbuf, sizeof(sbuf));
        cli_printf(out, ctx, "%s\n", sbuf);
    } else if (strcmp(argv[0], "wifi") == 0) {
        if (argc >= 2 && strcmp(argv[1], "probe") == 0) {
            int rc = wifi_sta_probe();
            bsp_sdio_info_t sdi;
            xr819_caps_t caps;
            bsp_sdio_get_info(&sdi);
            xr819_hif_get_caps(&caps);
            cli_printf(out, ctx,
                       "wifi probe rc=%d | SDIO: vid=0x%04x pid=0x%04x %u-bit clk=%luHz irq=%lu\n"
                       "  SDIO diag: cmd=%u err=%d rint=0x%08lx st=0x%08lx resp0=0x%08lx ccu=0x%08lx\n"
                       "  GPIO diag: PE_CFG0=0x%08lx PE_DAT=0x%08lx(pre=0x%08lx) PF_CFG0=0x%08lx\n"
                       "  XR819: ready=%d bufs=%ux%u hw=%u.%u fw=%u.%u dpll=0x%08lx label=\"%s\"\n",
                       rc, (unsigned)sdi.vendor_id, (unsigned)sdi.device_id,
                       (unsigned)sdi.bus_width, (unsigned long)sdi.clock_hz, (unsigned long)sdi.irq_count,
                       (unsigned)sdi.last_cmd, (int)sdi.last_err,
                       (unsigned long)sdi.last_rint, (unsigned long)sdi.last_status,
                       (unsigned long)sdi.last_resp0, (unsigned long)sdi.ccu_clk,
                       (unsigned long)sdi.pe_cfg0, (unsigned long)sdi.pe_dat,
                       (unsigned long)sdi.pe_dat_pre, (unsigned long)sdi.pf_cfg0,
                       caps.ready ? 1 : 0, (unsigned)caps.num_inp_ch_bufs, (unsigned)caps.size_inp_ch_buf,
                       (unsigned)caps.hw_id, (unsigned)caps.hw_sub_id,
                       (unsigned)caps.fw_ver, (unsigned)caps.fw_build,
                       (unsigned long)caps.dpll_val, caps.fw_label);
        } else if (argc >= 2 && strcmp(argv[1], "scan") == 0) {
            wifi_ap_info_t *aps = (wifi_ap_info_t *)malloc(WIFI_STA_MAX_SCAN_APS * sizeof(wifi_ap_info_t));
            if (!aps) {
                cli_printf(out, ctx, "OOM\n");
                return;
            }
            int cnt = wifi_sta_scan(aps, WIFI_STA_MAX_SCAN_APS, 5000U);
            if (cnt < 0) {
                cli_printf(out, ctx, "wifi scan failed (rc=%d)\n", cnt);
            } else {
                cli_printf(out, ctx, "Found %d APs:\n", cnt);
                for (int i = 0; i < cnt; i++) {
                    cli_printf(out, ctx, "  [%2d] ch=%2u rssi=%4d %-8s %02X:%02X:%02X:%02X:%02X:%02X  %s\n",
                               i, (unsigned)aps[i].channel, (int)aps[i].rssi,
                               wifi_sec_name(aps[i].sec),
                               aps[i].bssid[0], aps[i].bssid[1], aps[i].bssid[2],
                               aps[i].bssid[3], aps[i].bssid[4], aps[i].bssid[5],
                               aps[i].ssid[0] ? aps[i].ssid : "<hidden>");
                }
            }
            free(aps);
        } else if (argc >= 3 && strcmp(argv[1], "join") == 0) {
            const char *ssid = argv[2];
            const char *pass = (argc >= 4) ? argv[3] : NULL;
            int rc = wifi_sta_join(ssid, pass, 8000U);
            if (rc != 0) {
                cli_printf(out, ctx, "wifi join '%s' failed (rc=%d)\n", ssid, rc);
            } else {
                char ip[20], gw[20];
                bool bound = false;
                for (int i = 0; i < 60; i++) {
                    if (net_service_wifi_get_ip(ip, sizeof(ip), gw, sizeof(gw))) {
                        bound = true;
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
                if (bound) {
                    cli_printf(out, ctx, "wifi joined '%s' -> IP=%s GW=%s\n", ssid, ip, gw);
                } else {
                    cli_printf(out, ctx, "wifi joined '%s' (DHCP still pending, check 'wifi status')\n", ssid);
                }
            }
        } else if (argc >= 3 && strcmp(argv[1], "save") == 0) {
            const char *ssid = argv[2];
            const char *pass = (argc >= 4) ? argv[3] : NULL;
            syscfg_data_t *cfg = vfs_get_syscfg();
            if (!cfg) {
                cli_printf(out, ctx, "syscfg unavailable\n");
            } else {
                syscfg_set_wifi(cfg, ssid, pass, true);
                int rc = vfs_save_syscfg();
                if (rc == 0) {
                    cli_printf(out, ctx, "wifi saved '%s' (auto=1)\n", cfg->wifi_ssid);
                } else {
                    cli_printf(out, ctx, "wifi save failed (rc=%d)\n", rc);
                }
            }
        } else if (argc >= 2 && strcmp(argv[1], "clear") == 0) {
            syscfg_data_t *cfg = vfs_get_syscfg();
            if (!cfg) {
                cli_printf(out, ctx, "syscfg unavailable\n");
            } else {
                syscfg_clear_wifi(cfg);
                int rc = vfs_save_syscfg();
                if (rc == 0) {
                    cli_printf(out, ctx, "wifi config cleared\n");
                } else {
                    cli_printf(out, ctx, "wifi clear failed (rc=%d)\n", rc);
                }
            }
        } else if (argc >= 2 && strcmp(argv[1], "cfg") == 0) {
            syscfg_data_t *cfg = vfs_get_syscfg();
            cli_printf(out, ctx,
                       "Wi-Fi cfg: saved=%s auto=%u pass=%s\n",
                       (cfg && cfg->wifi_ssid[0]) ? cfg->wifi_ssid : "-",
                       (cfg && cfg->wifi_auto_connect) ? 1U : 0U,
                       (cfg && cfg->wifi_pass[0]) ? "set" : "none");
        } else if (argc >= 2 && (strcmp(argv[1], "disconnect") == 0 || strcmp(argv[1], "off") == 0)) {
            int rc = wifi_sta_disconnect();
            cli_printf(out, ctx, "wifi disconnect rc=%d\n", rc);
        } else if (argc < 2 || strcmp(argv[1], "status") == 0) {
            wifi_sta_status_t wst;
            xr819_caps_t caps;
            wifi_sta_get_status(&wst);
            xr819_hif_get_caps(&caps);
            char ip[20], gw[20];
            bool bound = net_service_wifi_get_ip(ip, sizeof(ip), gw, sizeof(gw));
            syscfg_data_t *cfg = vfs_get_syscfg();
            cli_printf(out, ctx,
                       "Wi-Fi: state=%s hw=%d mac=%02X:%02X:%02X:%02X:%02X:%02X\n"
                       "  SSID=%s ch=%u rssi=%d sec=%s aid=%u\n"
                       "  wl0 IP=%s GW=%s | data RX=%lu TX=%lu eapol=%lu/%lu | bh tx=%lu/%lu rx=%lu err=%lu\n"
                       "  saved=%s auto=%u pass=%s\n",
                       wifi_state_name(wst.state), wst.hw_ready ? 1 : 0,
                       wst.mac[0], wst.mac[1], wst.mac[2], wst.mac[3], wst.mac[4], wst.mac[5],
                       wst.ssid[0] ? wst.ssid : "-", (unsigned)wst.channel, (int)wst.rssi,
                       wifi_sec_name(wst.sec), (unsigned)wst.aid,
                       bound ? ip : "0.0.0.0", bound ? gw : "0.0.0.0",
                       (unsigned long)wst.rx_data_pkts, (unsigned long)wst.tx_data_pkts,
                       (unsigned long)wst.eapol_rx_pkts, (unsigned long)wst.eapol_tx_pkts,
                       (unsigned long)caps.tx_frames, (unsigned long)caps.tx_confirms,
                       (unsigned long)caps.rx_frames, (unsigned long)caps.bh_errors,
                       (cfg && cfg->wifi_ssid[0]) ? cfg->wifi_ssid : "-",
                       (cfg && cfg->wifi_auto_connect) ? 1U : 0U,
                       (cfg && cfg->wifi_pass[0]) ? "set" : "none");
            cli_printf(out, ctx,
                       "  diag: tx_fail=%lu cmd_tmo=%lu bss_lost=%lu deauth=%lu reinit=%lu\n",
                       (unsigned long)caps.tx_failures,
                       (unsigned long)caps.cmd_timeouts,
                       (unsigned long)wst.bss_lost_cnt,
                       (unsigned long)wst.deauth_cnt,
                       (unsigned long)wst.hard_reset_cnt);
        } else {
            cli_printf(out, ctx, "Usage: wifi [probe|scan|join <ssid> [pass]|save <ssid> [pass]|clear|cfg|disconnect|status]\n");
        }
    } else if (strcmp(argv[0], "mpy") == 0) {
        if (argc < 2 || strcmp(argv[1], "list") == 0) {
            int n = mpy_app_host_count();
            cli_printf(out, ctx, "MicroPython apps (%d):\n", n);
            for (int i = 0; i < n; i++) {
                const mpy_app_entry_t *e = mpy_app_host_get(i);
                if (e) {
                    cli_printf(out, ctx, "  [%d] %s - %s (%s)\n",
                               i, e->name, e->desc,
                               e->builtin_src ? "builtin" : e->script_path);
                }
            }
        } else if (strcmp(argv[1], "demo") == 0) {
            char *obuf = (char *)malloc(1024);
            if (!obuf) {
                cli_printf(out, ctx, "OOM\n");
                return;
            }
            static const char k_mpy_selftest[] =
                "import epass\n"
                "st = epass.prts_status()\n"
                "print('[mpy] ok ops=%d bat=%d up=%dms' % (st['operator_count'], epass.battery_raw(), epass.uptime_ms()))\n";
            int rc = mpy_app_host_eval(k_mpy_selftest, obuf, 1024);
            cli_printf(out, ctx, "%s[mpy demo rc=%d]\n", obuf, rc);
            free(obuf);
        } else if (strcmp(argv[1], "eval") == 0 && argc >= 3) {
            const char *p = strstr(line, "eval");
            if (p) {
                p += 4;
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '"' || *p == '\'') {
                    /* Allow raw or quoted code */
                }
            }
            const char *code = (argc == 3) ? argv[2] : (p ? p : argv[2]);
            char *obuf = (char *)malloc(1024);
            if (!obuf) {
                cli_printf(out, ctx, "OOM\n");
                return;
            }
            int rc = mpy_app_host_eval(code, obuf, 1024);
            cli_printf(out, ctx, "%s[mpy eval rc=%d]\n", obuf, rc);
            free(obuf);
        } else if (strcmp(argv[1], "run") == 0 && argc >= 3) {
            char *obuf = (char *)malloc(1024);
            if (!obuf) {
                cli_printf(out, ctx, "OOM\n");
                return;
            }
            int rc = mpy_app_host_run_file(argv[2], obuf, 1024);
            cli_printf(out, ctx, "%s[mpy run rc=%d]\n", obuf, rc);
            free(obuf);
        } else {
            cli_printf(out, ctx, "Usage: mpy [list|demo|eval <code>|run <path>]\n");
        }
    } else if (strcmp(argv[0], "bat") == 0) {
        bsp_battery_info_t bi;
        bool ok = bsp_battery_read(&bi);
        cli_printf(out, ctx,
                   "Battery: ok=%d raw=%d voltage=%lu mV pct=%d%% present=%d charging=%d reliable=%d\n",
                   ok ? 1 : 0, bi.raw, (unsigned long)bi.voltage_mv, bi.percent,
                   bi.present ? 1 : 0, bi.charging ? 1 : 0, bi.capacity_reliable ? 1 : 0);
    } else if (strcmp(argv[0], "hwc") == 0) {
        extern void ui_battery_set_hwc_manual(bool manual_on);
        if (argc >= 2 && strcmp(argv[1], "off") == 0) {
            ui_battery_set_hwc_manual(false);
            bsp_disp_hwc_battery_set(false, 0, false, true, 0xFFFFFFFFUL);
            cli_printf(out, ctx, "HWC battery overlay disabled (auto mode restored)\n");
        } else if (argc >= 2 && strcmp(argv[1], "on") == 0) {
            int pct = (argc >= 3) ? atoi(argv[2]) : 85;
            bool chrg = (argc >= 4 && strcmp(argv[3], "chrg") == 0);
            uint32_t col = chrg ? 0xFF33FF88UL : ((pct < 15) ? 0xFFFF3333UL : 0xFFFFFFFFUL);
            ui_battery_set_hwc_manual(true);
            bsp_disp_hwc_battery_set(true, pct, chrg, !chrg, col);
            cli_printf(out, ctx, "HWC battery overlay ON: pct=%d%% chrg=%d color=0x%08lx\n",
                       pct, chrg ? 1 : 0, (unsigned long)col);
        } else {
            bool en = false, chrg = false, sp = false;
            int pct = 0;
            uint32_t col = 0;
            bsp_disp_hwc_battery_get(&en, &pct, &chrg, &sp, &col);
            cli_printf(out, ctx, "HWC: en=%d pct=%d%% chrg=%d show_pct=%d color=0x%08lx yflip=%d\n",
                       en ? 1 : 0, pct, chrg ? 1 : 0, sp ? 1 : 0,
                       (unsigned long)col, bsp_disp_get_yflip() ? 1 : 0);
        }
    } else if (strcmp(argv[0], "sdrot") == 0) {
        if (argc >= 2 && strcmp(argv[1], "scale") == 0) {
            uint32_t sw = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 10) : 1920U;
            uint32_t sh = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 10) : 1080U;
            uint32_t ctrl = (argc >= 5) ? (uint32_t)strtoul(argv[4], NULL, 0) : 0x500U;
            uint32_t dw = (sw >> 1) & ~1U;
            uint32_t dh = (sh >> 1) & ~1U;
            uint32_t s_st = 0U, s_uv = 0U, s_sz = 0U;
            uint32_t d_st = 0U, d_uv = 0U, d_sz = 0U;
            bsp_cedrus_st12_layout(sw, sh, &s_st, &s_uv, &s_sz);
            bsp_cedrus_st12_layout(dw, dh, &d_st, &d_uv, &d_sz);
            uint8_t *src = (uint8_t *)bsp_dma_pool_alloc(s_sz, 4096U);
            uint8_t *dst = (uint8_t *)bsp_dma_pool_alloc(d_sz, 4096U);
            if (!src || !dst) {
                cli_printf(out, ctx, "sdrot scale DMA alloc failed (%lu + %lu B)\n",
                           (unsigned long)s_sz, (unsigned long)d_sz);
            } else {
                memset(src, 0x5A, s_uv);
                memset(src + s_uv, 0x80, s_sz - s_uv);
                uint32_t stx = s_st >> 5;
                uint32_t sty = (sh + 31U) >> 5;
                if (stx > 0U && sty > 0U) {
                    memset(src + ((0U * stx + 0U) << 10), 0x30, 1024U);
                    memset(src + ((0U * stx + (stx - 1U)) << 10), 0x70, 1024U);
                    memset(src + (((sty - 1U) * stx + 0U) << 10), 0xB0, 1024U);
                    memset(src + (((sty - 1U) * stx + (stx - 1U)) << 10), 0xE0, 1024U);
                }
                memset(dst, 0x00, d_sz);
                uint64_t t0 = bsp_timer_get_us64();
                int rc = bsp_cedrus_sdrot_ex(src, dst, sw, sh, dw, dh, ctrl);
                uint64_t dt = bsp_timer_get_us64() - t0;
                uint32_t dtx = d_st >> 5;
                uint32_t dty = (dh + 31U) >> 5;
                uint8_t tl = dst[((0U * dtx + 0U) << 10) + 0U];
                uint8_t tr = (dtx > 0U) ? dst[((0U * dtx + (dtx - 1U)) << 10) + 31U] : 0U;
                uint8_t bl = (dty > 0U) ? dst[(((dty - 1U) * dtx + 0U) << 10) + 0U] : 0U;
                uint8_t br = (dtx > 0U && dty > 0U) ? dst[(((dty - 1U) * dtx + (dtx - 1U)) << 10) + 31U] : 0U;
                uint32_t y_nz = 0U, uv_nz = 0U;
                for (uint32_t i = 0; i < d_uv; i += 64U) if (dst[i] != 0U) y_nz++;
                for (uint32_t i = d_uv; i < d_sz; i += 64U) if (dst[i] != 0U) uv_nz++;
                cli_printf(out, ctx,
                           "SDROT_SCALE %lux%lu->%lux%lu ctrl=0x%08lx: rc=%d time=%llu us "
                           "corners(TL=%02x TR=%02x BL=%02x BR=%02x) nz(Y=%lu/%lu UV=%lu/%lu)\n",
                           (unsigned long)sw, (unsigned long)sh,
                           (unsigned long)dw, (unsigned long)dh,
                           (unsigned long)ctrl, rc, (unsigned long long)dt,
                           (unsigned)tl, (unsigned)tr, (unsigned)bl, (unsigned)br,
                           (unsigned long)y_nz, (unsigned long)(d_uv / 64U),
                           (unsigned long)uv_nz, (unsigned long)((d_sz - d_uv) / 64U));
            }
            bsp_dma_pool_free(dst);
            bsp_dma_pool_free(src);
        } else {
            uint32_t deg = (argc >= 2) ? (uint32_t)strtoul(argv[1], NULL, 10) : 90U;
            uint32_t sz_src = 0, sz_dst = 0, uv_src = 0;
            bsp_cedrus_st12_layout(360U, 640U, NULL, &uv_src, &sz_src);
            bsp_cedrus_st12_layout((deg == 90U || deg == 270U) ? 640U : 360U,
                                   (deg == 90U || deg == 270U) ? 360U : 640U,
                                   NULL, NULL, &sz_dst);
            void *src = bsp_dma_pool_alloc(sz_src, 4096U);
            void *dst = bsp_dma_pool_alloc(sz_dst, 4096U);
            if (!src || !dst) {
                cli_printf(out, ctx, "sdrot DMA alloc failed (%lu + %lu B)\n",
                           (unsigned long)sz_src, (unsigned long)sz_dst);
            } else {
                memset(src, 0x5A, uv_src);
                memset((uint8_t *)src + uv_src, 0x80, sz_src - uv_src);
                memset(dst, 0x00, sz_dst);
                uint64_t t0 = bsp_timer_get_us64();
                int rc = bsp_cedrus_sdrot(src, dst, 360U, 640U, deg, false, false);
                uint64_t dt = bsp_timer_get_us64() - t0;
                uint32_t non_zero = 0;
                const uint8_t *dp = (const uint8_t *)dst;
                for (uint32_t i = 0; i < sz_dst; i += 64U) {
                    if (dp[i] != 0U) non_zero++;
                }
                cli_printf(out, ctx, "SDROT 360x640 deg=%lu: rc=%d time=%llu us sampled_nonzero=%lu\n",
                           (unsigned long)deg, rc, (unsigned long long)dt, (unsigned long)non_zero);
            }
            bsp_dma_pool_free(dst);
            bsp_dma_pool_free(src);
        }
    } else if (strcmp(argv[0], "bambu") == 0) {
#ifdef EPASS_BIGSCREEN_LITE
        if (argc < 2 || strcmp(argv[1], "stat") == 0) {
            char st[512];
            (void)bambu_panel_get_live_stats(st, sizeof(st));
            cli_printf(out, ctx, "BAMBU: %s\n", st);
        } else if (strcmp(argv[1], "scale") == 0 && argc >= 3) {
            uint32_t mode = (uint32_t)strtoul(argv[2], NULL, 0);
            uint32_t ctrl = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 0) : 0U;
            bambu_panel_set_vscale_ctrl(mode, ctrl);
            cli_printf(out, ctx, "BAMBU vscale set: mode=%lu ctrl=0x%08lx\n",
                       (unsigned long)mode, (unsigned long)ctrl);
        } else {
            cli_printf(out, ctx, "Usage: bambu [stat | scale <0|1|2|3> [ctrl_hex]]\n");
        }
#else
        cli_printf(out, ctx, "bambu CLI only available in EPASS_BIGSCREEN_LITE build\n");
#endif
    } else if (strcmp(argv[0], "panic") == 0) {
        if (argc >= 2 && strcmp(argv[1], "hard") == 0) {
            extern void bsp_panic(const char *msg);
            bsp_panic("CLI requested hard panic");
        } else {
            uint32_t ms = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 10) : 2000U;
            cli_printf(out, ctx, "Showing recoverable DEBE panic screen for %lu ms...\n",
                       (unsigned long)ms);
            bsp_disp_panic_preview(ms);
            cli_printf(out, ctx, "DEBE panic preview restored.\n");
        }
    } else if (strcmp(argv[0], "app") == 0) {
        if (argc < 2 || strcmp(argv[1], "list") == 0) {
            int n = epass_apps_native_count();
            cli_printf(out, ctx, "Native C apps (%d, running=%d):\n", n, epass_apps_is_running() ? 1 : 0);
            for (int i = 0; i < n; i++) {
                epass_app_meta_t m;
                if (epass_apps_get_meta(i, &m)) {
                    cli_printf(out, ctx, "  [%d] %-20s %s (%s)\n",
                               i, m.slug, m.name, m.needs_file ? "fg_ext" : "fg");
                }
            }
        } else if ((strcmp(argv[1], "run") == 0 || strcmp(argv[1], "switch") == 0) && argc >= 3) {
            epass_app_id_t id = epass_apps_find_by_slug(argv[2]);
            if (id == EPASS_APP_NONE) {
                cli_printf(out, ctx, "Unknown app '%s'. Try: app list\n", argv[2]);
            } else {
                const char *arg = (argc >= 4) ? argv[3] : NULL;
                bool is_sw = (strcmp(argv[1], "switch") == 0);
                bool ok = is_sw ? epass_apps_request_switch(id, arg)
                                : epass_apps_request_launch(id, arg);
                cli_printf(out, ctx, "%s '%s' arg='%s': %s\n",
                           is_sw ? "Switch" : "Launch",
                           argv[2], arg ? arg : "", ok ? "QUEUED" : "BUSY");
            }
        } else if (strcmp(argv[1], "reload") == 0) {
            extern void ui_backend_reload_applist(void);
            int dyn = epass_apps_rescan();
            ui_backend_reload_applist();
            cli_printf(out, ctx, "Reloaded apps: %d total (%d installed .epapp)\n",
                       epass_apps_native_count(), dyn);
        } else if (strcmp(argv[1], "stop") == 0) {
            epass_apps_request_stop();
            cli_printf(out, ctx, "Stop requested for running native app\n");
        } else {
            cli_printf(out, ctx, "Usage: app [list|reload|run|switch <slug> [path]|stop]\n");
        }
    } else if (strcmp(argv[0], "bootapp") == 0) {
        syscfg_data_t *c = vfs_get_syscfg();
        if (!c) {
            cli_printf(out, ctx, "syscfg unavailable\n");
        } else if (argc >= 2) {
            uint8_t ba = EPASS_BOOT_APP_NONE;
            if (!syscfg_parse_boot_app(argv[1], &ba)) {
                cli_printf(out, ctx, "Unknown bootapp '%s'. Usage: bootapp [none|bambu_panel|usb_cast]\n", argv[1]);
            } else {
                c->boot_app = ba;
                int rc = vfs_save_syscfg();
                cli_printf(out, ctx, "boot_app=%s saved (rc=%d)\n", syscfg_boot_app_name(c->boot_app), rc);
            }
        } else {
            cli_printf(out, ctx, "boot_app=%s (usage: bootapp [none|bambu_panel|usb_cast])\n",
                       syscfg_boot_app_name(c->boot_app));
        }
    } else if (strcmp(argv[0], "splash") == 0) {
        syscfg_data_t *cfg = vfs_get_syscfg();
        if (argc >= 2 && (strcmp(argv[1], "0") == 0 || strcmp(argv[1], "1") == 0)) {
            uint8_t st = (uint8_t)atoi(argv[1]);
            if (cfg) {
                cfg->boot_style = st;
                int rc = vfs_save_syscfg();
                cli_printf(out, ctx, "boot_style set to %u (%s) save rc=%d\n",
                           (unsigned)st, st ? "srgnboot BIOS" : "clean logo", rc);
            }
        } else if (argc >= 2 && strcmp(argv[1], "preview") == 0) {
            uint8_t st = (argc >= 3) ? (uint8_t)atoi(argv[2]) : (cfg ? cfg->boot_style : 0U);
            extern uint32_t *ui_host_get_scanout_fb(void);
            uint16_t *fb = (uint16_t *)ui_host_get_scanout_fb();
            if (fb) {
                bsp_disp_layer_config(2, 2, DISP_FMT_RGB565, DISP_SAFE_OFFSET_X, 0,
                                      DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT, DISP_SAFE_WIDTH * 2U,
                                      fb, 255, false);
                bsp_disp_layer_enable(2, true);
                bsp_disp_commit();
                boot_splash_show_logo_styled(fb, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT,
                                             st, 1U, "Display & DEBE Ready");
                if (st == 1U) {
                    vTaskDelay(pdMS_TO_TICKS(300));
                    boot_splash_update_progress(fb, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT, 2U, "Media & Assets");
                    vTaskDelay(pdMS_TO_TICKS(300));
                    boot_splash_update_progress(fb, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT, 3U, "LVGL & PRTS");
                    vTaskDelay(pdMS_TO_TICKS(300));
                    boot_splash_update_progress(fb, DISP_SAFE_WIDTH, DISP_SAFE_HEIGHT, 4U, "Video Ready");
                }
                vTaskDelay(pdMS_TO_TICKS(500));
                boot_splash_alpha_fade_out(2, 18U);
                bsp_disp_layer_enable(2, false);
                ui_host_bind_ui_layer();
                bsp_disp_commit();
                cli_printf(out, ctx, "Boot splash style %u preview + 18-frame fade done\n", (unsigned)st);
            }
        } else {
            uint8_t st = cfg ? cfg->boot_style : 0U;
            cli_printf(out, ctx, "boot_style=%u (%s). Usage: splash [0|1|preview <0|1>]\n",
                       (unsigned)st, st ? "srgnboot BIOS" : "clean logo");
        }
    } else if (strcmp(argv[0], "screenshot") == 0) {
        if (fido_security_lock_is_active()) {
            cli_printf(out, ctx, "[fido] blocked in hardware security mode\n");
            return;
        }
        const char *path = (argc >= 2) ? argv[1] : "1:/screenshot.bmp";
        uint64_t t0 = bsp_timer_get_us64();
        int rc = screenshot_save_bmp(path);
        uint64_t dt = (bsp_timer_get_us64() - t0) / 1000ULL;
        cli_printf(out, ctx, "screenshot '%s': %s (%llu ms, %u B)\n",
                   path, rc == 0 ? "OK" : "FAIL",
                   (unsigned long long)dt, (unsigned)SCREENSHOT_BMP_TOTAL_SIZE);
    } else if (strcmp(argv[0], "time") == 0) {
        if (argc >= 3 && strcmp(argv[1], "set") == 0) {
            uint64_t ep = strtoull(argv[2], NULL, 10);
            int8_t tz = (argc >= 4) ? (int8_t)atoi(argv[3]) : soft_clock_get_tz();
            soft_clock_set(ep, tz);
            syscfg_data_t *cfg = vfs_get_syscfg();
            if (cfg && cfg->tz_offset_hours != tz) {
                cfg->tz_offset_hours = tz;
                (void)vfs_save_syscfg();
            }
        }
        char iso[48], hm[16];
        soft_clock_format_iso(iso, sizeof(iso));
        soft_clock_format_hm(hm, sizeof(hm));
        cli_printf(out, ctx, "SoftClock: %s (HM=%s, set=%d)\n",
                   iso, hm, soft_clock_is_set() ? 1 : 0);
    } else if (strcmp(argv[0], "catalog") == 0) {
#ifdef EPASS_BIGSCREEN_LITE
        cli_printf(out, ctx, "{\"current\":0,\"count\":0,\"operators\":[]}\n");
#else
        if (argc >= 2 && strcmp(argv[1], "save") == 0) {
            bool ok = operator_catalog_save_cache();
            cli_printf(out, ctx, "catalog cache 1:/assets/.catalog.json: %s\n", ok ? "SAVED" : "FAIL");
        } else {
            char *j = (char *)malloc(2048);
            if (j) {
                (void)operator_catalog_build_json(j, 2048);
                out(j, ctx);
                free(j);
            }
        }
#endif
    } else if (strcmp(argv[0], "ota") == 0) {
        if (argc < 2 || strcmp(argv[1], "status") == 0) {
            ota_status_t st;
            (void)ota_get_status(&st);
            const plat_soc_info_t *soc = plat_soc_get_info();
            cli_printf(out, ctx,
                       "OTA A/B Status (SoC=%s %luMiB):\n"
                       "  booted=Slot %c (src=%u load=%lu ms) active=Slot %c confirmed=Slot %c\n"
                       "  trial=%d tries_left=%u rolled_back=%d rollbacks=%lu bc_seq=%lu\n"
                       "  Slot A: %s (%s)\n"
                       "  Slot B: %s (%s)\n",
                       soc->soc_name, (unsigned long)soc->dram_mib,
                       st.booted_slot == 0U ? 'A' : 'B', (unsigned)st.boot_source, (unsigned long)st.spl_load_ms,
                       st.active_slot == 0U ? 'A' : 'B', st.confirmed_slot == 0U ? 'A' : 'B',
                       st.trial_pending ? 1 : 0, (unsigned)st.tries_left,
                       st.rolled_back ? 1 : 0, (unsigned long)st.rollback_count, (unsigned long)st.bootctrl_seq,
                       st.slot_a_valid ? "VALID" : "EMPTY", st.slot_a_valid ? st.slot_a_tag : "-",
                       st.slot_b_valid ? "VALID" : "EMPTY", st.slot_b_valid ? st.slot_b_tag : "-");
        } else if (strcmp(argv[1], "inspect") == 0 && argc >= 3) {
            ota_image_info_t info;
            char err[128] = "";
            int rc = ota_inspect_file(argv[2], &info, err, sizeof(err));
            if (rc == OTA_OK) {
                cli_printf(out, ctx, "OTA image OK: %s soc=%s len=%lu B crc=0x%08lx tag=%s\n",
                           info.is_epu ? "EPU(universal)" : "EPFW",
                           plat_soc_name_from_id(info.soc_id),
                           (unsigned long)info.payload_len, (unsigned long)info.payload_crc,
                           info.build_tag);
            } else {
                cli_printf(out, ctx, "OTA inspect FAIL (rc=%d): %s\n", rc, err);
            }
        } else if (strcmp(argv[1], "flash") == 0 && argc >= 3) {
            char err[128] = "";
            cli_printf(out, ctx, "Flashing inactive A/B slot from '%s'...\n", argv[2]);
            int rc = ota_flash_file(argv[2], NULL, NULL, err, sizeof(err));
            if (rc == OTA_OK) {
                cli_printf(out, ctx, "OTA flash & readback CRC32 PASS! Run 'reboot' to trial-boot new slot.\n");
            } else {
                cli_printf(out, ctx, "OTA flash FAIL (rc=%d): %s\n", rc, err);
            }
        } else if (strcmp(argv[1], "confirm") == 0) {
            int rc = ota_confirm_current_slot();
            cli_printf(out, ctx, "OTA confirm rc=%d\n", rc);
        } else if (strcmp(argv[1], "rollback") == 0) {
            char err[128] = "";
            int rc = ota_request_rollback(err, sizeof(err));
            if (rc == OTA_OK) {
                cli_printf(out, ctx, "OTA rollback armed! Run 'reboot' to switch slot.\n");
            } else {
                cli_printf(out, ctx, "OTA rollback FAIL (rc=%d): %s\n", rc, err);
            }
        } else {
            cli_printf(out, ctx, "Usage: ota [status|inspect <path>|flash <path>|confirm|rollback]\n");
        }
    } else if (strcmp(argv[0], "firstboot") == 0) {
        syscfg_data_t *c = vfs_get_syscfg();
        if (argc >= 2 && strcmp(argv[1], "reset") == 0) {
            c->hw_configured = 0U;
            int rc = vfs_save_syscfg();
            cli_printf(out, ctx, "hw_configured=0 saved (rc=%d); will run HW wizard on next boot\n", rc);
        } else if (argc >= 2 && strcmp(argv[1], "run") == 0) {
            bool ok = epass_apps_request_launch(EPASS_APP_FIRSTBOOT_HW, NULL);
            cli_printf(out, ctx, "firstboot wizard launch: %s\n", ok ? "QUEUED" : "BUSY");
        } else if (argc >= 3 && strcmp(argv[1], "rev") == 0) {
            int r = -1;
            if (strcmp(argv[2], "0.2") == 0) r = EPASS_BOARD_REV_0_2;
            else if (strcmp(argv[2], "0.3") == 0) r = EPASS_BOARD_REV_0_3;
            else if (strcmp(argv[2], "0.5") == 0) r = EPASS_BOARD_REV_0_5;
            else if (strcmp(argv[2], "0.6") == 0) r = EPASS_BOARD_REV_0_6;
            else if (strcmp(argv[2], "b0.1") == 0 || strcmp(argv[2], "B0.1") == 0) r = EPASS_BOARD_REV_B0_1;
            if (r >= 0 && firstboot_wizard_is_active()) {
                firstboot_wizard_remote_set(r, -1, -1, false, false);
                cli_printf(out, ctx, "firstboot draft rev=v%s\n", argv[2]);
            } else {
                cli_printf(out, ctx, "Invalid rev or wizard not active\n");
            }
        } else if (argc >= 3 && strcmp(argv[1], "screen") == 0) {
            int s = -1;
            if (strcmp(argv[2], "laowu") == 0) s = EPASS_SCREEN_LAOWU;
            else if (strcmp(argv[2], "hsd") == 0) s = EPASS_SCREEN_HSD;
            else if (strcmp(argv[2], "boe") == 0) s = EPASS_SCREEN_BOE;
            else if (strcmp(argv[2], "hg4274") == 0) s = EPASS_SCREEN_HG4274;
            else if (strcmp(argv[2], "lcd10") == 0 || strcmp(argv[2], "ssd2828") == 0) s = EPASS_SCREEN_LCD10_SSD2828;
            if (s >= 0 && firstboot_wizard_is_active()) {
                firstboot_wizard_remote_set(-1, s, -1, false, false);
                cli_printf(out, ctx, "firstboot draft screen=%s\n", argv[2]);
            } else {
                cli_printf(out, ctx, "Invalid screen or wizard not active\n");
            }
        } else if (argc >= 3 && strcmp(argv[1], "swap") == 0) {
            if (firstboot_wizard_is_active()) {
                firstboot_wizard_remote_set(-1, -1, atoi(argv[2]) ? 1 : 0, false, false);
                cli_printf(out, ctx, "firstboot draft swap_br=%d\n", atoi(argv[2]) ? 1 : 0);
            } else {
                cli_printf(out, ctx, "Wizard not active\n");
            }
        } else if (argc >= 2 && strcmp(argv[1], "preview") == 0) {
            if (firstboot_wizard_is_active()) {
                firstboot_wizard_remote_set(-1, -1, -1, true, false);
                cli_printf(out, ctx, "firstboot live panel preview requested\n");
            } else {
                cli_printf(out, ctx, "Wizard not active\n");
            }
        } else if (argc >= 2 && strcmp(argv[1], "confirm") == 0) {
            if (firstboot_wizard_is_active()) {
                firstboot_wizard_remote_set(-1, -1, -1, false, true);
                cli_printf(out, ctx, "firstboot confirm requested\n");
            } else {
                cli_printf(out, ctx, "Wizard not active\n");
            }
        } else {
            cli_printf(out, ctx, "hw_configured=%u wizard_active=%d (use: firstboot [run|reset|rev|screen|swap|preview|confirm])\n",
                       (unsigned)c->hw_configured, firstboot_wizard_is_active() ? 1 : 0);
        }
    } else if (strcmp(argv[0], "onboarding") == 0) {
        syscfg_data_t *c = vfs_get_syscfg();
        if (argc >= 2 && strcmp(argv[1], "reset") == 0) {
            c->onboarding_done = 0U;
            int rc = vfs_save_syscfg();
            cli_printf(out, ctx, "onboarding_done=0 saved (rc=%d); will auto-launch on next boot\n", rc);
        } else if (argc >= 2 && strcmp(argv[1], "done") == 0) {
            c->onboarding_done = 1U;
            int rc = vfs_save_syscfg();
            cli_printf(out, ctx, "onboarding_done=1 saved (rc=%d)\n", rc);
        } else if (argc >= 2 && strcmp(argv[1], "run") == 0) {
#ifdef EPASS_BIGSCREEN_LITE
            cli_printf(out, ctx, "quick_start disabled in EPASS_BIGSCREEN_LITE build\n");
#else
            extern void quick_start_set_first_boot_mode(bool is_first_boot);
            quick_start_set_first_boot_mode(true);
            bool ok = epass_apps_request_launch(EPASS_APP_QUICK_START, NULL);
            cli_printf(out, ctx, "onboarding launch: %s\n", ok ? "QUEUED" : "BUSY");
#endif
        } else {
            cli_printf(out, ctx, "onboarding_done=%u (use: onboarding reset|done|run)\n",
                       (unsigned)c->onboarding_done);
        }
    } else if (strcmp(argv[0], "reboot") == 0) {
        if (argc >= 2 && (strcmp(argv[1], "bootloader") == 0 || strcmp(argv[1], "bl") == 0)) {
            int rc = ota_request_bootloader();
            if (rc != OTA_OK) {
                cli_printf(out, ctx, "Failed to arm Bootloader entry (rc=%d)\n", rc);
                return;
            }
            cli_printf(out, ctx, "Bootloader one-shot armed -> rebooting into Stage 1.5 Bootloader...\n");
        } else {
            cli_printf(out, ctx, "Syncing NAND & rebooting via sunxi watchdog...\n");
        }
        epass_safe_reboot();
    } else {
        cli_printf(out, ctx, "Unknown command: %s (type 'help')\n", argv[0]);
    }
#endif
}

#ifndef EPASS_HOST_TEST
static void uart_out_cb(const char *s, void *ctx)
{
    (void)ctx;
    bsp_uart0_puts(s);
}

static void cli_task(void *arg)
{
    char line[256];
    size_t pos = 0;

    (void)arg;
    bsp_uart0_enable_rx_irq();
    bsp_uart0_puts("\nepass-freertos> ");

    for (;;) {
        char buf[32];
        size_t n = bsp_uart0_read_isr_buffered(buf, sizeof(buf), portMAX_DELAY);
        for (size_t i = 0; i < n; i++) {
            char ch = buf[i];
            if (ch == '\r' || ch == '\n') {
                bsp_uart0_puts("\n");
                line[pos] = '\0';
                cli_shell_process_line(line, uart_out_cb, NULL);
                pos = 0;
                bsp_uart0_puts("epass-freertos> ");
            } else if (ch == '\b' || ch == 0x7F) {
                if (pos > 0U) {
                    pos--;
                    bsp_uart0_puts("\b \b");
                }
            } else if ((unsigned char)ch >= 0x20U && pos + 1U < sizeof(line)) {
                line[pos++] = ch;
                bsp_uart0_putc(ch);
            }
        }
    }
}

void cli_shell_start_task(void)
{
    xTaskCreate(cli_task, "cli", 8192, NULL, 4, NULL);
}
#endif
