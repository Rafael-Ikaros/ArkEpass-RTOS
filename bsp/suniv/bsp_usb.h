#ifndef BSP_USB_H
#define BSP_USB_H

#include <stdbool.h>
#include <stdint.h>

/* Initialize suniv F1C200s USB OTG PHY, clocks, SRAM D routing, and IRQ 26 */
void bsp_usb_hw_init(void);
void bsp_usb_hw_deinit(void);

/* Enable/disable USB D+ soft-connect pull-up for clean re-enumeration */
void bsp_usb_set_softconn(bool connect);

/* Optional High-Speed chirp enable (default false = Full-Speed per epass.dtsi) */
void bsp_usb_set_hs_enable(bool enable);
bool bsp_usb_get_hs_enable(void);

uint32_t bsp_usb_get_irq_count(void);

#endif /* BSP_USB_H */
