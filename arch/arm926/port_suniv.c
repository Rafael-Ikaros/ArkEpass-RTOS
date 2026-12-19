#include "FreeRTOS.h"
#include "task.h"

#include "bsp_intc.h"
#include "bsp_timer.h"

#define portINITIAL_SPSR                   ((StackType_t)0x1F) /* System mode, ARM mode, IRQ/FIQ enabled */
#define portINSTRUCTION_SIZE               ((StackType_t)4)
#define portNO_CRITICAL_SECTION_NESTING    ((StackType_t)0)

volatile uint32_t ulCriticalNesting = 9999UL;
volatile uint32_t ulPortYieldRequired = 0;

static void suniv_tick_isr(uint32_t irq, void *arg)
{
    (void)irq;
    (void)arg;
    bsp_timer0_clear_irq();
    if (xTaskIncrementTick() != pdFALSE) {
        ulPortYieldRequired = 1;
    }
}

StackType_t *pxPortInitialiseStack(StackType_t *pxTopOfStack,
                                   TaskFunction_t pxCode,
                                   void *pvParameters)
{
    StackType_t *pxOriginalTOS = pxTopOfStack;

    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)pxCode + portINSTRUCTION_SIZE; /* PC (+4 for SUBS PC, LR, #4) */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x00000000;    /* R14 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)pxOriginalTOS; /* R13 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x12121212;    /* R12 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x11111111;    /* R11 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x10101010;    /* R10 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x09090909;    /* R9 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x08080808;    /* R8 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x07070707;    /* R7 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x06060606;    /* R6 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x05050505;    /* R5 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x04040404;    /* R4 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x03030303;    /* R3 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x02020202;    /* R2 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)0x01010101;    /* R1 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)pvParameters;  /* R0 */
    pxTopOfStack--;
    *pxTopOfStack = (StackType_t)portINITIAL_SPSR;
    pxTopOfStack--;
    *pxTopOfStack = portNO_CRITICAL_SECTION_NESTING;

    return pxTopOfStack;
}

void vPortISRStartFirstTask(void) __attribute__((naked));
void vPortISRStartFirstTask(void)
{
    portRESTORE_CONTEXT();
}

void vPortYieldProcessor(void) __attribute__((naked));
void vPortYieldProcessor(void)
{
    __asm volatile ("ADD LR, LR, #4");
    portSAVE_CONTEXT();
    vTaskSwitchContext();
    portRESTORE_CONTEXT();
}

void vPortIRQHandler(void) __attribute__((naked));
void vPortIRQHandler(void)
{
    portSAVE_CONTEXT();
    __asm volatile ("bl bsp_intc_dispatch_and_yield");
    portRESTORE_CONTEXT();
}

void bsp_intc_dispatch_and_yield(void)
{
    ulPortYieldRequired = 0;
    bsp_intc_dispatch();
    if (ulPortYieldRequired) {
        ulPortYieldRequired = 0;
        vTaskSwitchContext();
    }
}

void vPortEnterCritical(void)
{
    portDISABLE_INTERRUPTS();
    ulCriticalNesting++;
}

void vPortExitCritical(void)
{
    if (ulCriticalNesting > portNO_CRITICAL_SECTION_NESTING) {
        ulCriticalNesting--;
        if (ulCriticalNesting == portNO_CRITICAL_SECTION_NESTING) {
            portENABLE_INTERRUPTS();
        }
    }
}

BaseType_t xPortStartScheduler(void)
{
    bsp_timer_init_tick(configTICK_RATE_HZ, suniv_tick_isr);
    vPortISRStartFirstTask();
    return 0;
}

void vPortEndScheduler(void)
{
    for (;;) {
        uint32_t zero = 0;
        __asm volatile ("mcr p15, 0, %0, c7, c0, 4" :: "r"(zero) : "memory");
    }
}
