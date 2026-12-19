#ifndef CHERRYUSB_CONFIG_H
#define CHERRYUSB_CONFIG_H

#include <stdio.h>

#define CONFIG_USB_PRINTF(...) printf(__VA_ARGS__)

#ifndef CONFIG_USB_DBG_LEVEL
#define CONFIG_USB_DBG_LEVEL USB_DBG_WARNING
#endif

/* Suniv MUSB uses PIO FIFO (no USB DMA), so normal cacheable RAM is safe */
#define CONFIG_USB_ALIGN_SIZE 4
#define USB_NOCACHE_RAM_SECTION

/* ================= USB Device Stack Configuration ================ */
#define CONFIG_USBDEV_MAX_BUS 1
#define CONFIG_USBDEV_REQUEST_BUFFER_LEN 512
#define CONFIG_USBDEV_ADVANCE_DESC
#define CONFIG_USBDEV_MTP_MAX_PATHNAME 256
#define CONFIG_USBDEV_MTP_MAX_OBJECTS  256

/* MSC (optional mass storage reader mode) */
#define CONFIG_USBDEV_MSC_MAX_LUN 1
#define CONFIG_USBDEV_MSC_MAX_BUFSIZE 4096
#define CONFIG_USBDEV_MSC_MANUFACTURER_STRING "Rhodes"
#define CONFIG_USBDEV_MSC_PRODUCT_STRING      "ArkEPass"
#define CONFIG_USBDEV_MSC_VERSION_STRING      "1.00"
#define CONFIG_USBDEV_MSC_THREAD
#define CONFIG_USBDEV_MSC_PRIO 4
#define CONFIG_USBDEV_MSC_STACKSIZE 4096

/* RNDIS + LwIP */
#define CONFIG_USBDEV_RNDIS_RESP_BUFFER_SIZE 156
#define CONFIG_USBDEV_RNDIS_ETH_MAX_FRAME_SIZE 1580
#define CONFIG_USBDEV_RNDIS_VENDOR_ID 0x00001D6B
#define CONFIG_USBDEV_RNDIS_VENDOR_DESC "Rhodes Island ArkEPass"
#define CONFIG_USBDEV_RNDIS_USING_LWIP

/* ================= MUSB Sunxi Configuration ================ */
#define CONFIG_USB_MUSB_SUNXI
#define CONFIG_USB_MUSB_EP_NUM 4
#define CONFIG_USB_MUSB_PIPE_NUM 4

/* Default Full-Speed per epass.dtsi for reliable enumeration across cables/hubs */
/* #define CONFIG_USB_HS */

#ifndef usb_phyaddr2ramaddr
#define usb_phyaddr2ramaddr(addr) (addr)
#endif
#ifndef usb_ramaddr2phyaddr
#define usb_ramaddr2phyaddr(addr) (addr)
#endif

#endif /* CHERRYUSB_CONFIG_H */
