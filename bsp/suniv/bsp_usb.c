#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "bsp_intc.h"
#include "bsp_timer.h"
#include "bsp_usb.h"
#include "suniv_regs.h"
#include "usb_config.h"
#include "usb_musb_reg.h"
#include "usbd_core.h"

/* CCU registers for USB OTG & PHY0 */
#define CCU_BUS_CLK_GATING0     (SUNIV_CCU_BASE + 0x060)
#define CCU_USBPHY_CFG          (SUNIV_CCU_BASE + 0x0CC)
#define CCU_BUS_SOFT_RST0       (SUNIV_CCU_BASE + 0x2C0)

/* SRAM D routing register (SUNIV_SRAM_CTL_BASE + 0x04, bit 0: 0=CPU, 1=USB OTG) */
#define SRAM_CTL_CFG1           (SUNIV_SRAM_CTL_BASE + 0x04)

/* Suniv USB PHY registers (base = SUNIV_USB_OTG_BASE + 0x400 = 0x01C13400) */
#define SUNIV_USB_PHY_BASE      (SUNIV_MUSB_BASE + 0x400)
#define USB_PHY_ISCR            (SUNIV_USB_PHY_BASE + 0x00)
#define USB_PHY_PHYCTL_A10      (SUNIV_USB_PHY_BASE + 0x04)

/* ISCR bits (matching Linux phy-sun4i-usb.c) */
#define ISCR_ID_PULLUP_EN       BIT(17)
#define ISCR_DPDM_PULLUP_EN     BIT(16)
#define ISCR_FORCE_ID_MASK      (3UL << 14)
#define ISCR_FORCE_ID_HIGH      (3UL << 14) /* Peripheral (B-device) */
#define ISCR_FORCE_VBUS_MASK    (3UL << 12)
#define ISCR_FORCE_VBUS_HIGH    (3UL << 12) /* VBUS valid */

/* Suniv MUSB vendor register */
#define SUNXI_MUSB_POWER        (SUNIV_MUSB_BASE + 0x40)
#define SUNXI_MUSB_VEND0        (SUNIV_MUSB_BASE + 0x43)

/* PHY serial write control */
#define PHYCTL_DATA             BIT(7)
#define PHY_RES45_CAL_EN        0x0C
#define PHY_TX_AMPLITUDE_TUNE   0x20
#define PHY_DISCON_TH_SEL       0x2A

static volatile uint32_t s_usb_irq_count = 0;
static bool s_hs_enable = false;

static void suniv_usb_phy_write(uint32_t addr, uint32_t data, int len)
{
    volatile uint32_t *phyctl32 = (volatile uint32_t *)USB_PHY_PHYCTL_A10;
    volatile uint8_t  *phyctl8  = (volatile uint8_t *)USB_PHY_PHYCTL_A10;

    for (int i = 0; i < len; i++) {
        uint32_t tmp = *phyctl32;
        tmp &= ~(0xFFUL << 8);
        tmp |= ((addr + (uint32_t)i) << 8);
        *phyctl32 = tmp;

        uint8_t b = *phyctl8;
        if (data & 1U) {
            b |= (uint8_t)PHYCTL_DATA;
        } else {
            b &= (uint8_t)~PHYCTL_DATA;
        }
        b &= (uint8_t)~BIT(0);
        *phyctl8 = b;

        /* Pulse USBC0 clock bit */
        *phyctl8 = (uint8_t)(b | BIT(0));
        bsp_udelay(1);
        *phyctl8 = b;
        bsp_udelay(1);

        data >>= 1;
    }
}

static void usb_otg_isr(uint32_t irq, void *arg)
{
    (void)irq;
    (void)arg;
    s_usb_irq_count++;
    USBD_IRQHandler(0);
}

void bsp_usb_hw_init(void)
{
    /* 1. Route SRAM D to USB OTG FIFO */
    REG32(SRAM_CTL_CFG1) |= BIT(0);

    /* 2. Reset & gate USB OTG AHB clock and USB PHY0 clock */
    REG32(CCU_BUS_SOFT_RST0) &= ~BIT(24);
    REG32(CCU_USBPHY_CFG) &= ~(BIT(0) | BIT(1));
    bsp_udelay(50);

    REG32(CCU_BUS_CLK_GATING0) |= BIT(24);
    REG32(CCU_BUS_SOFT_RST0) |= BIT(24);
    REG32(CCU_USBPHY_CFG) |= BIT(1) | BIT(0);
    bsp_mdelay(2);

    /* 3. Suniv USB PHY0 calibration & tuning (suniv_f1c100s_cfg in phy-sun4i-usb.c) */
    suniv_usb_phy_write(PHY_RES45_CAL_EN, 0x01, 1);
    suniv_usb_phy_write(PHY_TX_AMPLITUDE_TUNE, 0x14, 5);
    suniv_usb_phy_write(PHY_DISCON_TH_SEL, 0x03, 2);

    /* 4. Force B-device (peripheral) + VBUS valid + DP/DM pullup enable */
    uint32_t iscr = REG32(USB_PHY_ISCR);
    iscr &= ~(ISCR_FORCE_ID_MASK | ISCR_FORCE_VBUS_MASK);
    iscr |= ISCR_DPDM_PULLUP_EN | ISCR_ID_PULLUP_EN |
            ISCR_FORCE_ID_HIGH | ISCR_FORCE_VBUS_HIGH;
    REG32(USB_PHY_ISCR) = iscr;

    /* 5. Put MUSB into PIO mode */
    *(volatile uint8_t *)SUNXI_MUSB_VEND0 = 0x00;

    /* 6. Register & enable IRQ 26 */
    bsp_intc_register(SUNIV_IRQ_USBOTG, usb_otg_isr, NULL);
    bsp_intc_enable(SUNIV_IRQ_USBOTG);
}

void bsp_usb_hw_deinit(void)
{
    bsp_intc_disable(SUNIV_IRQ_USBOTG);
    *(volatile uint8_t *)SUNXI_MUSB_POWER &= (uint8_t)~USB_POWER_SOFTCONN;

    uint32_t iscr = REG32(USB_PHY_ISCR);
    iscr &= ~(ISCR_DPDM_PULLUP_EN | ISCR_ID_PULLUP_EN);
    REG32(USB_PHY_ISCR) = iscr;
}

void bsp_usb_set_softconn(bool connect)
{
    if (connect) {
        *(volatile uint8_t *)SUNXI_MUSB_POWER |= (uint8_t)USB_POWER_SOFTCONN;
    } else {
        *(volatile uint8_t *)SUNXI_MUSB_POWER &= (uint8_t)~USB_POWER_SOFTCONN;
    }
}

void bsp_usb_set_hs_enable(bool enable)
{
    s_hs_enable = enable;
}

bool bsp_usb_get_hs_enable(void)
{
    return s_hs_enable;
}

uint32_t bsp_usb_get_irq_count(void)
{
    return s_usb_irq_count;
}

/* ---------- CherryUSB Sunxi MUSB Glue ---------- */

static struct musb_fifo_cfg s_musb_device_table[] = {
    { .ep_num = 0, .style = FIFO_TXRX, .maxpacket = 64,   },
    { .ep_num = 1, .style = FIFO_TX,   .maxpacket = 1024, },
    { .ep_num = 1, .style = FIFO_RX,   .maxpacket = 1024, },
    { .ep_num = 2, .style = FIFO_TX,   .maxpacket = 512,  },
    { .ep_num = 2, .style = FIFO_RX,   .maxpacket = 512,  },
    { .ep_num = 3, .style = FIFO_TX,   .maxpacket = 512,  },
    { .ep_num = 3, .style = FIFO_RX,   .maxpacket = 512,  },
};

uint8_t usbd_get_musb_fifo_cfg(struct musb_fifo_cfg **cfg)
{
    *cfg = s_musb_device_table;
    return (uint8_t)(sizeof(s_musb_device_table) / sizeof(s_musb_device_table[0]));
}

uint32_t usb_get_musb_ram_size(void)
{
    return 8192U;
}

void usbd_musb_delay_ms(uint8_t ms)
{
    bsp_mdelay(ms);
}

void usb_dc_low_level_init(void)
{
    bsp_usb_hw_init();
}

void usb_dc_low_level_deinit(void)
{
    bsp_usb_hw_deinit();
}
