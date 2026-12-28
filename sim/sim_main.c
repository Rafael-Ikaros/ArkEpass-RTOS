#define _GNU_SOURCE
#include "bsp_timer.h"
#include "sim_internal.h"
#include "syscfg.h"
#include "ui/ui_theme.h"
#include "ui_host.h"
#include "vfs_storage.h"

#include <ctype.h>
#include <execinfo.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

sim_config_t g_sim_cfg = {
    .theme = NULL,
    .boot_style = -1,
    .fel_first_boot = false,
    .ota_upgrade_boot = false,
    .headless = false,
    .record_path = NULL,
    .duration_sec = 0.0,
    .script = NULL,
    .nand_dir = "build-sim/sim_nand",
    .sd_dir = "build-sim/sim_sd",
    .repo_root = ".",
};

static void on_crash(int sig)
{
    void *bt[32];
    int n = backtrace(bt, 32);
    fprintf(stderr, "\n[sim] FATAL signal %d, backtrace (%d frames):\n", sig, n);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}

static void on_signal(int sig)
{
    (void)sig;
    sim_request_quit();
}

static void print_usage(const char *prog)
{
    printf("Usage: %s [options]\n"
           "  --theme <id|idx>      Initial theme id (e.g. prts, rhine, endfield) or numeric index\n"
           "  --boot-style <0|1>    Boot splash style (0=clean logo, 1=BIOS progress)\n"
           "  --fel-first-boot      Simulate fresh FEL flash (QuickStart -> 9.6s startup ceremony)\n"
           "  --ota-upgrade-boot    Simulate OTA upgrade to v1.5.0 (one-time startup ceremony)\n"
           "  --headless            Run offscreen without SDL2 window\n"
           "  --record <out.mp4>    Record 720x1280 @ 30fps MP4 via FFmpeg\n"
           "  --duration <sec>      Exit gracefully after N seconds\n"
           "  --script <cmds>       Comma-separated commands: wait:<ms>,key:<0..4>,theme:<id|idx>,launch_anim:<id|idx>,scr:<name>\n"
           "  --nand-dir <dir>      Virtual SPI-NAND directory (default: build-sim/sim_nand)\n"
           "  --sd-dir <dir>        Virtual TF/SD directory (default: build-sim/sim_sd)\n"
           "  --repo-root <dir>     Repository root for syncing assets/theme_packs (default: .)\n",
           prog);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGABRT, on_crash);
    signal(SIGSEGV, on_crash);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            g_sim_cfg.theme = argv[++i];
        } else if (strcmp(argv[i], "--boot-style") == 0 && i + 1 < argc) {
            g_sim_cfg.boot_style = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fel-first-boot") == 0) {
            g_sim_cfg.fel_first_boot = true;
        } else if (strcmp(argv[i], "--ota-upgrade-boot") == 0) {
            g_sim_cfg.ota_upgrade_boot = true;
        } else if (strcmp(argv[i], "--headless") == 0) {
            g_sim_cfg.headless = true;
        } else if (strcmp(argv[i], "--record") == 0 && i + 1 < argc) {
            g_sim_cfg.record_path = argv[++i];
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            g_sim_cfg.duration_sec = atof(argv[++i]);
        } else if (strcmp(argv[i], "--script") == 0 && i + 1 < argc) {
            g_sim_cfg.script = argv[++i];
        } else if (strcmp(argv[i], "--nand-dir") == 0 && i + 1 < argc) {
            g_sim_cfg.nand_dir = argv[++i];
        } else if (strcmp(argv[i], "--sd-dir") == 0 && i + 1 < argc) {
            g_sim_cfg.sd_dir = argv[++i];
        } else if (strcmp(argv[i], "--repo-root") == 0 && i + 1 < argc) {
            g_sim_cfg.repo_root = argv[++i];
        } else {
            fprintf(stderr, "[sim] Unknown argument: %s\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    extern void bsp_timer_init(void);
    bsp_timer_init();

    if (sim_vfs_setup(g_sim_cfg.nand_dir, g_sim_cfg.sd_dir, g_sim_cfg.repo_root) != 0) {
        fprintf(stderr, "[sim] sim_vfs_setup failed\n");
        return 1;
    }

    syscfg_data_t *cfg = vfs_get_syscfg();
    bool cfg_dirty = false;
    if (g_sim_cfg.theme && g_sim_cfg.theme[0]) {
        bool is_num = true;
        for (const char *p = g_sim_cfg.theme; *p; p++) {
            if (!isdigit((unsigned char)*p)) { is_num = false; break; }
        }
        if (is_num) {
            ui_theme_refresh_list();
            int idx = atoi(g_sim_cfg.theme);
            const char *tid = ui_theme_id(idx);
            syscfg_set_active_theme(cfg, (tid && tid[0]) ? tid : "prts");
        } else if (syscfg_is_valid_theme_id(g_sim_cfg.theme)) {
            syscfg_set_active_theme(cfg, g_sim_cfg.theme);
        }
        cfg->ui_theme = (strcmp(syscfg_get_active_theme(cfg), "prts") == 0) ? 1U : 0U;
        cfg_dirty = true;
    }
    if (g_sim_cfg.boot_style == 0 || g_sim_cfg.boot_style == 1) {
        cfg->boot_style = (uint8_t)g_sim_cfg.boot_style;
        cfg_dirty = true;
    }
    if (g_sim_cfg.fel_first_boot) {
        cfg->hw_configured = 1U;
        cfg->onboarding_done = 0U;
        cfg->first_boot_anim_done = 0U;
        cfg->migration_flags &= (uint8_t)(~SYSCFG_MIG_V150_CEREMONY);
        cfg_dirty = true;
    } else if (g_sim_cfg.ota_upgrade_boot) {
        cfg->hw_configured = 1U;
        cfg->onboarding_done = 1U;
        cfg->first_boot_anim_done = 0U;
        cfg->migration_flags &= (uint8_t)(~SYSCFG_MIG_V150_CEREMONY);
        cfg_dirty = true;
    }
    if (cfg_dirty) {
        (void)vfs_save_syscfg();
    }

    printf("[sim] Starting ArkEPass-RTOS PC Simulator (theme=%s, boot_style=%u, fel_first_boot=%d, ota_upgrade_boot=%d, headless=%d)\n",
           syscfg_get_active_theme(cfg), (unsigned)cfg->boot_style,
           g_sim_cfg.fel_first_boot ? 1 : 0, g_sim_cfg.ota_upgrade_boot ? 1 : 0,
           g_sim_cfg.headless ? 1 : 0);

    if (sim_disp_start(g_sim_cfg.headless, g_sim_cfg.record_path) != 0) {
        fprintf(stderr, "[sim] sim_disp_start failed\n");
        return 1;
    }

    if (ui_host_start() != 0) {
        fprintf(stderr, "[sim] ui_host_start failed\n");
        sim_disp_stop();
        return 1;
    }

    if (g_sim_cfg.script) {
        sim_script_start(g_sim_cfg.script);
    }

    /* Main thread: steady 30fps compositor + SDL2 event pump + FFmpeg recorder */
    const uint64_t frame_us = 33333ULL; /* 30 fps */
    uint64_t t_start = bsp_timer_get_us64();
    uint64_t next_tick = t_start;
    uint64_t limit_us = (g_sim_cfg.duration_sec > 0.0)
        ? (uint64_t)(g_sim_cfg.duration_sec * 1000000.0) : 0ULL;

    while (!sim_should_quit()) {
        sim_disp_poll_events();
        sim_disp_compose_and_present();

        uint64_t now = bsp_timer_get_us64();
        if (limit_us > 0ULL && (now - t_start) >= limit_us) {
            printf("[sim] Reached duration %.2fs -> exiting cleanly\n", g_sim_cfg.duration_sec);
            sim_request_quit();
            break;
        }

        next_tick += frame_us;
        if (next_tick > now) {
            uint64_t wait_us = next_tick - now;
            struct timespec ts = { (time_t)(wait_us / 1000000ULL), (long)((wait_us % 1000000ULL) * 1000ULL) };
            nanosleep(&ts, NULL);
        } else if (now - next_tick > 150000ULL) {
            next_tick = now;
        }
    }

    sim_script_stop();
    sim_disp_stop();
    printf("[sim] Exited cleanly\n");
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}
