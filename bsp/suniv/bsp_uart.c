#include <stdio.h>
#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "bsp_ccu.h"
#include "bsp_intc.h"
#include "bsp_uart.h"
#include "bsp_wdt.h"
#include "suniv_regs.h"

#define CCU_BUS_CLK_GATING2 (SUNIV_CCU_BASE + 0x068)
#define CCU_BUS_SOFT_RST2   (SUNIV_CCU_BASE + 0x2D0)

/* Port E (index 4): base = PIO + 4 * 0x24 = PIO + 0x90 */
#define PIO_PE_CFG0         (SUNIV_PIO_BASE + 0x90 + 0x00)
#define PIO_PE_PUL0         (SUNIV_PIO_BASE + 0x90 + 0x1C)

/* DesignWare APB UART0 (reg-shift = 2, 32-bit aligned) */
#define UART0_RBR           (SUNIV_UART0_BASE + 0x00)
#define UART0_THR           (SUNIV_UART0_BASE + 0x00)
#define UART0_DLL           (SUNIV_UART0_BASE + 0x00)
#define UART0_IER           (SUNIV_UART0_BASE + 0x04)
#define UART0_DLH           (SUNIV_UART0_BASE + 0x04)
#define UART0_IIR           (SUNIV_UART0_BASE + 0x08)
#define UART0_FCR           (SUNIV_UART0_BASE + 0x08)
#define UART0_LCR           (SUNIV_UART0_BASE + 0x0C)
#define UART0_MCR           (SUNIV_UART0_BASE + 0x10)
#define UART0_LSR           (SUNIV_UART0_BASE + 0x14)
#define UART0_USR           (SUNIV_UART0_BASE + 0x7C)

#define UART_LSR_DR         BIT(0)
#define UART_LSR_THRE       BIT(5)
#define UART_LCR_WLEN8      0x03UL
#define UART_LCR_DLAB       BIT(7)
#define UART_FCR_FIFO_EN    BIT(0)
#define UART_FCR_RX_RESET   BIT(1)
#define UART_FCR_TX_RESET   BIT(2)
#define UART_IER_ERBFI      BIT(0)

#define RX_RING_SIZE        256U
#define LOG_RING_SIZE       8192U

static volatile char s_rx_ring[RX_RING_SIZE];
static volatile uint32_t s_rx_head = 0;
static volatile uint32_t s_rx_tail = 0;
static SemaphoreHandle_t s_rx_sem = NULL;
static StaticSemaphore_t s_rx_sem_buf;

static char s_log_ring[LOG_RING_SIZE];
static volatile uint32_t s_log_head = 0;
static volatile uint32_t s_log_count = 0;

extern void bsp_disp_panic_screen(const char *title, const char *detail);

static inline void log_ring_push(char c)
{
    if (c == '\r') {
        return;
    }
    s_log_ring[s_log_head] = c;
    s_log_head = (s_log_head + 1U) & (LOG_RING_SIZE - 1U);
    if (s_log_count < LOG_RING_SIZE) {
        s_log_count++;
    }
}

size_t bsp_log_ring_copy_tail(char *dst, size_t max_len)
{
    if (!dst || max_len == 0U) {
        return 0U;
    }
    uint32_t total = s_log_count;
    uint32_t copy = total;
    if (copy >= max_len) {
        copy = (uint32_t)(max_len - 1U);
    }
    uint32_t start = (s_log_head + LOG_RING_SIZE - copy) & (LOG_RING_SIZE - 1U);
    for (uint32_t i = 0; i < copy; i++) {
        dst[i] = s_log_ring[(start + i) & (LOG_RING_SIZE - 1U)];
    }
    dst[copy] = '\0';
    return (size_t)copy;
}

static void uart0_isr(uint32_t irq, void *arg)
{
    BaseType_t woken = pdFALSE;
    uint32_t iir;

    (void)irq;
    (void)arg;

    iir = REG32(UART0_IIR) & 0x0FU;
    if ((iir & 0x01U) == 0U) {
        while (REG32(UART0_LSR) & UART_LSR_DR) {
            char ch = (char)(REG32(UART0_RBR) & 0xFFU);
            uint32_t next = (s_rx_head + 1U) % RX_RING_SIZE;
            if (next != s_rx_tail) {
                s_rx_ring[s_rx_head] = ch;
                s_rx_head = next;
            }
            if (s_rx_sem != NULL) {
                xSemaphoreGiveFromISR(s_rx_sem, &woken);
            }
        }
        /* Clear busy-detect / line-status if triggered */
        if (iir == 0x07U) {
            (void)REG32(UART0_USR);
        }
    }
    portYIELD_FROM_ISR(woken);
}

void bsp_uart0_init(uint32_t baud)
{
    uint32_t apb_hz;
    uint32_t div;
    uint32_t val;

    /* Enable PIO and UART0 bus clocks, deassert UART0 reset */
    REG32(CCU_BUS_CLK_GATING2) |= BIT(19) | BIT(20);
    REG32(CCU_BUS_SOFT_RST2) &= ~BIT(20);
    for (volatile int i = 0; i < 50; i++) {}
    REG32(CCU_BUS_SOFT_RST2) |= BIT(20);

    /* Configure PE0 (RX) and PE1 (TX) to function 5 (UART0) with pull-up */
    val = REG32(PIO_PE_CFG0);
    val &= ~((0x7UL << 0) | (0x7UL << 4));
    val |= (0x5UL << 0) | (0x5UL << 4);
    REG32(PIO_PE_CFG0) = val;

    val = REG32(PIO_PE_PUL0);
    val &= ~((0x3UL << 0) | (0x3UL << 2));
    val |= (0x1UL << 0) | (0x1UL << 2);
    REG32(PIO_PE_PUL0) = val;

    apb_hz = bsp_ccu_get_apb_hz();
    div = (apb_hz + (8U * baud)) / (16U * baud);
    if (div == 0U) {
        div = 1U;
    }

    REG32(UART0_IER) = 0;
    REG32(UART0_MCR) = 0x03UL; /* DTR + RTS */
    REG32(UART0_FCR) = UART_FCR_FIFO_EN | UART_FCR_RX_RESET | UART_FCR_TX_RESET;

    REG32(UART0_LCR) = UART_LCR_DLAB | UART_LCR_WLEN8;
    REG32(UART0_DLL) = div & 0xFFU;
    REG32(UART0_DLH) = (div >> 8) & 0xFFU;
    REG32(UART0_LCR) = UART_LCR_WLEN8;

    s_rx_head = 0;
    s_rx_tail = 0;
}

void bsp_uart0_enable_rx_irq(void)
{
    if (s_rx_sem == NULL) {
        s_rx_sem = xSemaphoreCreateBinaryStatic(&s_rx_sem_buf);
    }
    bsp_intc_register(SUNIV_IRQ_UART0, uart0_isr, NULL);
    bsp_intc_enable(SUNIV_IRQ_UART0);
    REG32(UART0_IER) = UART_IER_ERBFI;
}

void bsp_uart0_putc(char c)
{
    log_ring_push(c);
    while (!(REG32(UART0_LSR) & UART_LSR_THRE)) {
    }
    REG32(UART0_THR) = (uint32_t)(uint8_t)c;
}

void bsp_uart0_puts(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            bsp_uart0_putc('\r');
        }
        bsp_uart0_putc(*s++);
    }
}

int bsp_uart0_getc_nonblock(void)
{
    if (s_rx_tail != s_rx_head) {
        char c = s_rx_ring[s_rx_tail];
        s_rx_tail = (s_rx_tail + 1U) % RX_RING_SIZE;
        return (int)(uint8_t)c;
    }
    if (REG32(UART0_LSR) & UART_LSR_DR) {
        return (int)(REG32(UART0_RBR) & 0xFFU);
    }
    return -1;
}

int bsp_uart0_getc_blocking(void)
{
    int ch;
    while ((ch = bsp_uart0_getc_nonblock()) < 0) {
        if (s_rx_sem != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
            xSemaphoreTake(s_rx_sem, pdMS_TO_TICKS(50));
        }
    }
    return ch;
}

size_t bsp_uart0_read_isr_buffered(char *dst, size_t max_len, uint32_t timeout_ms)
{
    size_t n = 0;

    if (max_len == 0U) {
        return 0U;
    }

    while (n < max_len) {
        if (s_rx_tail != s_rx_head) {
            dst[n++] = s_rx_ring[s_rx_tail];
            s_rx_tail = (s_rx_tail + 1U) % RX_RING_SIZE;
            continue;
        }
        if (n > 0U) {
            break;
        }
        if (s_rx_sem != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
            TickType_t ticks = (timeout_ms == portMAX_DELAY) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
            if (xSemaphoreTake(s_rx_sem, ticks) != pdTRUE) {
                break;
            }
        } else {
            break;
        }
    }
    return n;
}

static size_t fault_append_str(char *dst, size_t cap, size_t pos, const char *s)
{
    if (!dst || cap == 0U || !s) return pos;
    while (*s && pos + 1U < cap) {
        dst[pos++] = *s++;
    }
    dst[pos] = '\0';
    return pos;
}

static size_t fault_append_hex32(char *dst, size_t cap, size_t pos, uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    for (int shift = 28; shift >= 0 && pos + 1U < cap; shift -= 4) {
        dst[pos++] = hex[(v >> shift) & 0xFU];
    }
    dst[pos] = '\0';
    return pos;
}

/* Zero-Newlib, zero-heap ARM926 exception dump (called from ABT/UND/FIQ stack with IRQs off).
 * regs[0..18] layout from start.S fault_common:
 *   [0]=exc_lr [1]=spsr [2]=dfsr [3]=far [4]=task_sp [5]=task_lr [6..18]=r0..r12 */
void bsp_fault_dump_c(uint32_t type, const uint32_t *regs)
{
    static const char *const names[] = { "UNK", "UND", "PABT", "DABT", "RESV", "FIQ" };
    const char *name = (type < 6U) ? names[type] : "UNK";

    bsp_wdt_disable();

    uint32_t lr      = regs ? regs[0] : 0U;
    uint32_t spsr    = regs ? regs[1] : 0U;
    uint32_t dfsr    = regs ? regs[2] : 0U;
    uint32_t far     = regs ? regs[3] : 0U;
    uint32_t task_sp = regs ? regs[4] : 0U;
    uint32_t task_lr = regs ? regs[5] : 0U;
    uint32_t pc_est  = (type == 3U) ? (lr - 8U) :
                       ((type == 1U || type == 2U || type == 5U) ? (lr - 4U) : lr);

    const char *tname = "?";
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        TaskHandle_t cur = xTaskGetCurrentTaskHandle();
        if (cur != NULL) {
            const char *n = pcTaskGetName(cur);
            if (n != NULL && n[0] != '\0') {
                tname = n;
            }
        }
    }

    char line[160];
    size_t p = 0U;
    p = fault_append_str(line, sizeof(line), p, "\n*** ARM926 EXCEPTION [");
    p = fault_append_str(line, sizeof(line), p, name);
    p = fault_append_str(line, sizeof(line), p, "] task=");
    p = fault_append_str(line, sizeof(line), p, tname);
    p = fault_append_str(line, sizeof(line), p, " pc=0x");
    p = fault_append_hex32(line, sizeof(line), p, pc_est);
    p = fault_append_str(line, sizeof(line), p, " lr=0x");
    p = fault_append_hex32(line, sizeof(line), p, lr);
    p = fault_append_str(line, sizeof(line), p, " ***\n");
    bsp_uart0_puts(line);

    p = 0U;
    p = fault_append_str(line, sizeof(line), p, "  spsr=0x");
    p = fault_append_hex32(line, sizeof(line), p, spsr);
    p = fault_append_str(line, sizeof(line), p, " dfsr=0x");
    p = fault_append_hex32(line, sizeof(line), p, dfsr);
    p = fault_append_str(line, sizeof(line), p, " far=0x");
    p = fault_append_hex32(line, sizeof(line), p, far);
    p = fault_append_str(line, sizeof(line), p, " sp=0x");
    p = fault_append_hex32(line, sizeof(line), p, task_sp);
    p = fault_append_str(line, sizeof(line), p, " tlr=0x");
    p = fault_append_hex32(line, sizeof(line), p, task_lr);
    p = fault_append_str(line, sizeof(line), p, "\n");
    bsp_uart0_puts(line);

    if (regs) {
        static const char *const rnames[13] = {
            "r0=", " r1=", " r2=", " r3=",
            "r4=", " r5=", " r6=", " r7=",
            "r8=", " r9=", " r10=", " r11=", " r12="
        };
        for (int row = 0; row < 3; row++) {
            int first = row * 4;
            int last  = (row == 2) ? 13 : (first + 4);
            p = 0U;
            p = fault_append_str(line, sizeof(line), p, "  ");
            for (int i = first; i < last; i++) {
                p = fault_append_str(line, sizeof(line), p, rnames[i]);
                p = fault_append_hex32(line, sizeof(line), p, regs[6 + i]);
            }
            p = fault_append_str(line, sizeof(line), p, "\n");
            bsp_uart0_puts(line);
        }
    }
    bsp_uart0_puts("(press 'r' on UART0 to reboot)\n");

    char summary[96];
    p = 0U;
    p = fault_append_str(summary, sizeof(summary), p, name);
    p = fault_append_str(summary, sizeof(summary), p, " ");
    p = fault_append_str(summary, sizeof(summary), p, tname);
    p = fault_append_str(summary, sizeof(summary), p, " PC=");
    p = fault_append_hex32(summary, sizeof(summary), p, pc_est);
    p = fault_append_str(summary, sizeof(summary), p, " FAR=");
    p = fault_append_hex32(summary, sizeof(summary), p, far);
    bsp_disp_panic_screen("ARM926 CPU EXCEPTION", summary);

    for (;;) {
        int ch = bsp_uart0_getc_nonblock();
        if (ch == 'r' || ch == 'R') {
            bsp_wdt_reboot_now();
        }
    }
}
