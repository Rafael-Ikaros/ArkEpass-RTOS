#include <stdio.h>
#include "FreeRTOS.h"
#include "task.h"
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

static void heartbeat_task(void *arg)
{
    uint32_t secs = 0;
    bool wdt_armed = false;
    (void)arg;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        secs++;
        if (!wdt_armed && ui_host_is_running()) {
            bsp_wdt_enable(16U);
            wdt_armed = true;
            printf("[wdt] hardware watchdog armed (16s timeout)\n");
        } else if (wdt_armed) {
            bsp_wdt_kick();
        }
        ui_host_poll_ota_trial_confirm();
        /* Keep periodic alive log lightweight once CLI is active */
        if ((secs % 5U) == 0U && secs <= 10U) {
            printf("[rtos] heartbeat #%lu uptime=%llu ms\n",
                   (unsigned long)(secs / 5U),
                   (unsigned long long)(bsp_timer_get_us64() / 1000ULL));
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
    printf("\n============================================\n");
    printf("  ArkEPass RTOS (A/B Universal)\n");
    printf("  SoC=%s (%s, %lu MiB)  CPU=%lu MHz\n",
           soc->soc_name, soc->arch_name, (unsigned long)soc->dram_mib,
           (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL));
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
