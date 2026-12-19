#pragma once

#include <stddef.h>
#include <stdint.h>

void bsp_uart0_init(uint32_t baud);
void bsp_uart0_enable_rx_irq(void);
void bsp_uart0_putc(char c);
void bsp_uart0_puts(const char *s);
int bsp_uart0_getc_nonblock(void);
int bsp_uart0_getc_blocking(void);
size_t bsp_uart0_read_isr_buffered(char *dst, size_t max_len, uint32_t timeout_ms);

/* Lock-free 4 KiB UART log ring buffer for DEBE visual panic screen */
size_t bsp_log_ring_copy_tail(char *dst, size_t max_len);
