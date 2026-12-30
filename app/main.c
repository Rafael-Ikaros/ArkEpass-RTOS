#include <stdio.h>
#include "FreeRTOS.h"
#include "task.h"
#include "arm926_mem.h"
#include "bsp_ccu.h"
#include "bsp_intc.h"
#include "bsp_timer.h"
#include "bsp_uart.h"
#include "bsp_wdt.h"
#include "bsp_pwm.h"
#include "bsp_lradc.h"
#include "bsp_i2c.h"
#include "bsp_disp.h"
#include "suniv_regs.h"
#include "vfs_storage.h"
#include "plat_soc.h"
#include "cli_shell.h"
#include "ui_host.h"

extern size_t bsp_heap_free_bytes(void);
extern size_t bsp_heap_min_free_bytes(void);
extern const uint8_t __rodata_start__[];
extern const uint8_t __rodata_end__[];

static uint32_t s_rodata_boot_crc = 0U;

uint32_t bsp_rodata_calc_crc32(size_t *out_len)
{
    static uint32_t crc_tab[256];
    static bool crc_inited = false;
    if (!crc_inited) {
        for (uint32_t i = 0U; i < 256U; i++) {
            uint32_t c = i;
            for (int b = 0; b < 8; b++) {
                c = (c & 1U) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
            }
            crc_tab[i] = c;
        }
        crc_inited = true;
    }
    uintptr_t start = (uintptr_t)__rodata_start__;
    uintptr_t end   = (uintptr_t)__rodata_end__;
    const uint8_t *p = __rodata_start__;
    size_t len = (end > start) ? (size_t)(end - start) : 0U;
    if (out_len) *out_len = len;
    uint32_t crc = 0xFFFFFFFFUL;
    for (size_t i = 0U; i < len; i++) {
        crc = crc_tab[(crc ^ p[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFUL;
}

uint32_t bsp_rodata_boot_crc32(void)
{
    return s_rodata_boot_crc;
}

static size_t raw_append_str(char *dst, size_t cap, size_t pos, const char *s)
{
    if (!dst || cap == 0U || !s) return pos;
    while (*s && pos + 1U < cap) {
        dst[pos++] = *s++;
    }
    dst[pos] = '\0';
    return pos;
}

static size_t raw_append_u32(char *dst, size_t cap, size_t pos, uint32_t v)
{
    char tmp[12];
    size_t n = 0U;
    do {
        tmp[n++] = (char)('0' + (v % 10U));
        v /= 10U;
    } while (v != 0U && n < sizeof(tmp));
    while (n > 0U && pos + 1U < cap) {
        dst[pos++] = tmp[--n];
    }
    dst[pos] = '\0';
    return pos;
}

static size_t raw_append_hex32(char *dst, size_t cap, size_t pos, uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    for (int sh = 28; sh >= 0 && pos + 1U < cap; sh -= 4) {
        dst[pos++] = hex[(v >> sh) & 0xFU];
    }
    dst[pos] = '\0';
    return pos;
}

/* Zero-Newlib, zero-heap stall dump emitted right before withholding WDT kick */
static void dump_wdt_stall_raw(uint32_t up_s, uint32_t ui_hb, uint32_t lv_hb,
                               uint32_t dec_frames, bool app_mode)
{
    static TaskStatus_t s_stall_tasks[20];
    uint32_t wdt_cfg = 0U, wdt_mode = 0U;
    bsp_wdt_get_regs(&wdt_cfg, &wdt_mode);

    char line[192];
    size_t p = 0U;
    p = raw_append_str(line, sizeof(line), p, "\n[WDT-STALL] UI stalled >=10s! up=");
    p = raw_append_u32(line, sizeof(line), p, up_s);
    p = raw_append_str(line, sizeof(line), p, "s mode=");
    p = raw_append_str(line, sizeof(line), p, app_mode ? "app" : "ui");
    p = raw_append_str(line, sizeof(line), p, " ui=");
    p = raw_append_u32(line, sizeof(line), p, ui_hb);
    p = raw_append_str(line, sizeof(line), p, " lv=");
    p = raw_append_u32(line, sizeof(line), p, lv_hb);
    p = raw_append_str(line, sizeof(line), p, " dec=");
    p = raw_append_u32(line, sizeof(line), p, dec_frames);
    p = raw_append_str(line, sizeof(line), p, " vsync=");
    p = raw_append_u32(line, sizeof(line), p, bsp_disp_get_vsync_count());
    p = raw_append_str(line, sizeof(line), p, "\n");
    bsp_uart0_puts(line);

    p = 0U;
    p = raw_append_str(line, sizeof(line), p, "[WDT-STALL] free=");
    p = raw_append_u32(line, sizeof(line), p, (uint32_t)(bsp_heap_free_bytes() / 1024U));
    p = raw_append_str(line, sizeof(line), p, "K min=");
    p = raw_append_u32(line, sizeof(line), p, (uint32_t)(bsp_heap_min_free_bytes() / 1024U));
    p = raw_append_str(line, sizeof(line), p, "K mp=");
    p = raw_append_u32(line, sizeof(line), p, (uint32_t)ui_host_get_video_status());
    p = raw_append_str(line, sizeof(line), p, " scr=");
    p = raw_append_u32(line, sizeof(line), p, ui_host_get_current_screen());
    p = raw_append_str(line, sizeof(line), p, " wdt_cfg=0x");
    p = raw_append_hex32(line, sizeof(line), p, wdt_cfg);
    p = raw_append_str(line, sizeof(line), p, " wdt_mode=0x");
    p = raw_append_hex32(line, sizeof(line), p, wdt_mode);
    p = raw_append_str(line, sizeof(line), p, "\n");
    bsp_uart0_puts(line);

    uint32_t total_rt = 0U;
    UBaseType_t n = uxTaskGetSystemState(s_stall_tasks, 20U, &total_rt);
    static const char st_ch[] = "XRBSDF";
    for (UBaseType_t i = 0; i < n; i++) {
        uint32_t st = (uint32_t)s_stall_tasks[i].eCurrentState;
        char c = (st < 6U) ? st_ch[st] : '?';
        p = 0U;
        p = raw_append_str(line, sizeof(line), p, "  task=");
        p = raw_append_str(line, sizeof(line), p, s_stall_tasks[i].pcTaskName ? s_stall_tasks[i].pcTaskName : "?");
        p = raw_append_str(line, sizeof(line), p, " st=");
        if (p + 1U < sizeof(line)) { line[p++] = c; line[p] = '\0'; }
        p = raw_append_str(line, sizeof(line), p, " prio=");
        p = raw_append_u32(line, sizeof(line), p, (uint32_t)s_stall_tasks[i].uxCurrentPriority);
        p = raw_append_str(line, sizeof(line), p, " hwm=");
        p = raw_append_u32(line, sizeof(line), p, (uint32_t)s_stall_tasks[i].usStackHighWaterMark);
        p = raw_append_str(line, sizeof(line), p, "\n");
        bsp_uart0_puts(line);
    }
    bsp_uart0_puts("[WDT-STALL] withholding WDT kick -> hardware reset in <=16s\n");
}

static void heartbeat_task(void *arg)
{
    uint32_t secs = 0U;
    bool wdt_armed = false;
    bool stall_latched = false;
    uint32_t last_ui_hb = 0U;
    uint32_t last_lv_hb = 0U;
    uint32_t stall_secs = 0U;
    (void)arg;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        secs++;

        uint32_t ui_hb = ui_host_get_heartbeat();
        uint32_t lv_hb = ui_host_get_lv_heartbeat();
        uint32_t dec_f = ui_host_get_video_frames();
        bool app_mode  = ui_host_is_app_running();

        if (!wdt_armed && ui_host_is_running()) {
            bsp_wdt_enable(16U);
            uint32_t wcfg = 0U, wmode = 0U;
            bsp_wdt_get_regs(&wcfg, &wmode);
            wdt_armed = true;
            last_ui_hb = ui_hb;
            last_lv_hb = lv_hb;
            stall_secs = 0U;
            printf("[wdt] hardware watchdog armed (16s timeout, cfg=0x%08lx mode=0x%08lx)\n",
                   (unsigned long)wcfg, (unsigned long)wmode);
        } else if (wdt_armed && !stall_latched) {
            if (bsp_wdt_is_suspended()) {
                /* OTA flash / NAND / SD format in progress: reset stall window */
                last_ui_hb = ui_hb;
                last_lv_hb = lv_hb;
                stall_secs = 0U;
            } else {
                bool alive = app_mode ? (lv_hb != last_lv_hb) : (ui_hb != last_ui_hb);
                last_ui_hb = ui_hb;
                last_lv_hb = lv_hb;
                if (alive) {
                    stall_secs = 0U;
                    bsp_wdt_kick();
                } else {
                    stall_secs++;
                    if (stall_secs >= 10U) {
                        uint32_t up_s = (uint32_t)(bsp_timer_get_us64() / 1000000ULL);
                        dump_wdt_stall_raw(up_s, ui_hb, lv_hb, dec_f, app_mode);
                        stall_latched = true;
                        /* Stop kicking WDT so hardware resets cleanly within 16s */
                    } else {
                        bsp_wdt_kick();
                    }
                }
            }
        }

        if (!stall_latched) {
            ui_host_poll_ota_trial_confirm();
            if ((secs % 5U) == 0U && secs <= 10U) {
                printf("[rtos] heartbeat #%lu uptime=%llu ms\n",
                       (unsigned long)(secs / 5U),
                       (unsigned long long)(bsp_timer_get_us64() / 1000ULL));
            } else if ((secs % 60U) == 0U) {
                uint32_t up_s = (uint32_t)(bsp_timer_get_us64() / 1000000ULL);
                printf("[hb] up=%lus free=%uK min=%uK dec=%lu ui=%lu\n",
                       (unsigned long)up_s,
                       (unsigned)(bsp_heap_free_bytes() / 1024U),
                       (unsigned)(bsp_heap_min_free_bytes() / 1024U),
                       (unsigned long)dec_f,
                       (unsigned long)ui_hb);
            }
        }
    }
}

void bsp_panic(const char *msg)
{
    portDISABLE_INTERRUPTS();
    bsp_wdt_disable();
    bsp_uart0_puts("\n*** PANIC: ");
    bsp_uart0_puts(msg ? msg : "unknown");
    bsp_uart0_puts(" ***\n(press 'r' on UART0 to reboot)\n");
    bsp_disp_panic_screen("ARKEPASS RTOS PANIC", msg ? msg : "fatal error");
    for (;;) {
        int ch = bsp_uart0_getc_nonblock();
        if (ch == 'r' || ch == 'R') {
            bsp_wdt_reboot_now();
        }
    }
}

void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    bsp_uart0_puts("\n*** STACK OVERFLOW in task: ");
    bsp_uart0_puts(pcTaskName ? pcTaskName : "?");
    bsp_uart0_puts(" ***\n");
    bsp_panic("stack overflow");
}

void vApplicationMallocFailedHook(void)
{
    bsp_panic("FreeRTOS malloc failed");
}

/* Static memory for Idle & Timer tasks (required when configSUPPORT_STATIC_ALLOCATION=1) */
static StaticTask_t s_idle_tcb;
static StackType_t s_idle_stack[configMINIMAL_STACK_SIZE];
static StaticTask_t s_timer_tcb;
static StackType_t s_timer_stack[configTIMER_TASK_STACK_DEPTH];

void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer,
                                   StackType_t **ppxIdleTaskStackBuffer,
                                   configSTACK_DEPTH_TYPE *pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer = &s_idle_tcb;
    *ppxIdleTaskStackBuffer = s_idle_stack;
    *pulIdleTaskStackSize = configMINIMAL_STACK_SIZE;
}

void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer,
                                    StackType_t **ppxTimerTaskStackBuffer,
                                    configSTACK_DEPTH_TYPE *pulTimerTaskStackSize)
{
    *ppxTimerTaskTCBBuffer = &s_timer_tcb;
    *ppxTimerTaskStackBuffer = s_timer_stack;
    *pulTimerTaskStackSize = configTIMER_TASK_STACK_DEPTH;
}

int main(void)
{
    bsp_ccu_init();
    bsp_dram_qos_init();
    bsp_timer_init_highres();
    bsp_intc_init();
    bsp_uart0_init(115200);
    plat_soc_init();

    const plat_soc_info_t *soc = plat_soc_get_info();
    const epass_boot_handoff_t *ho = plat_boot_handoff_get();
    size_t rodata_len = 0U;
    s_rodata_boot_crc = bsp_rodata_calc_crc32(&rodata_len);
    printf("\n============================================\n");
    printf("  ArkEPass RTOS (A/B Universal)\n");
    printf("  SoC=%s (%s, %lu MiB)  CPU=%lu MHz  DRAM=%lu MHz\n",
           soc->soc_name, soc->arch_name, (unsigned long)soc->dram_mib,
           (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL),
           (unsigned long)(bsp_ccu_get_dram_hz() / 1000000UL));
    printf("  .rodata CRC32=0x%08lx (%lu KiB)\n",
           (unsigned long)s_rodata_boot_crc, (unsigned long)(rodata_len / 1024U));
    if (ho) {
        const char *bname = (ho->boot_source == EPASS_BOOT_SRC_SD)
                                ? "TF/SD"
                                : (ho->booted_slot == 0U ? "Slot A" : "Slot B");
        printf("  Boot=%s (src=%u trial=%u rb=%u load=%lu ms tag=%s)\n",
               bname,
               (unsigned)ho->boot_source, (unsigned)ho->was_trial,
               (unsigned)ho->rolled_back, (unsigned long)ho->spl_load_ms,
               ho->build_tag);
    }
    printf("============================================\n");

    vfs_storage_init(false); /* Milestone 6: writable SPI-NAND DHARA+FatFs enabled */
    {
        vfs_status_t vst;
        vfs_storage_get_status(&vst);
        char sd_sz[28], nand_sz[28];
        vfs_format_kib_pair(vst.sd_free_kib, vst.sd_total_kib, sd_sz, sizeof(sd_sz));
        vfs_format_kib_pair(vst.nand_free_kib, vst.nand_total_kib, nand_sz, sizeof(nand_sz));
        printf("[vfs] SD=%d (%s)  NAND=%d (%s, ro=%d)\n",
               vst.sd_mounted ? 1 : 0, sd_sz,
               vst.nand_mounted ? 1 : 0, nand_sz,
               vst.nand_read_only ? 1 : 0);
    }
    bsp_pwm0_init();
    bsp_lradc_init();
    {
        const syscfg_data_t *cfg = vfs_get_syscfg();
        bsp_gpadc_init_for_board(cfg ? cfg->board_rev : EPASS_BOARD_REV_0_6);
    }
    bsp_i2c0_init(100000U);
    if (bsp_cardkb_probe()) {
        printf("[i2c] CardKB detected @ 0x5F\n");
    }

    xTaskCreate(heartbeat_task, "heartbeat", 2048, NULL, 2, NULL);
    cli_shell_start_task();
    ui_host_start();

    vTaskStartScheduler();
    bsp_panic("scheduler returned");
    return 0;
}
