#include "usb_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "bsp_mmc.h"
#include "bsp_spinand.h"
#include "bsp_timer.h"
#include "bsp_usb.h"
#include "cli_shell.h"
#include "net_service.h"
#include "plat_soc.h"
#include "suniv_regs.h"
#include "usbd_core.h"
#include "usb_mtp.h"
#include "usbd_cdc_acm.h"
#include "usbd_hid.h"
#include "usbd_msc.h"
#include "usbd_rndis.h"
#include "usb_epm_responder.h"
#include "usb_mtp_responder.h"
#include "vfs_storage.h"

#define USB_EP_IN          0x81
#define USB_EP_OUT         0x02
#define USB_EP_INT         0x83
#define USB_FIDO_EP_IN     0x81
#define USB_FIDO_EP_OUT    0x01
#define USB_FIDO_KBD_EP_IN 0x82

#define EPASS_USB_VID   0x1D6B
#define EPASS_PID_MTP   0x0101
#define EPASS_PID_CDC   0x0102
#define EPASS_PID_RNDIS 0x0103
#define EPASS_PID_MSC   0x0104
#define EPASS_PID_EPASS 0x0203
#define EPASS_PID_FIDO  0x0204

#ifdef CONFIG_USB_HS
#define EPASS_BULK_MPS  512
#else
#define EPASS_BULK_MPS  64
#endif

#define WCID_VENDOR_CODE 0x01

static usb_svc_mode_t        s_mode = USB_SVC_MODE_NONE;
static volatile bool         s_configured = false;
static bool                  s_stack_active = false;
static usb_dirty_notify_fn_t s_dirty_cb = NULL;
static SemaphoreHandle_t     s_mode_mtx = NULL;

/* ============================================================================
 * Descriptors (distinct PID per mode so Windows binds clean drivers on switch)
 * ============================================================================ */

static const uint8_t s_wcid_msos_str[18] = {
    0x12, USB_DESCRIPTOR_TYPE_STRING,
    'M', 0, 'S', 0, 'F', 0, 'T', 0, '1', 0, '0', 0, '0', 0,
    WCID_VENDOR_CODE, 0x00,
};

static const uint8_t s_wcid_compat_mtp[40] = {
    0x28, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x04, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01,
    'M', 'T', 'P', 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0,
};

static const uint8_t s_wcid_props_mtp[142] = {
    0x8E, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x05, 0x00,
    0x01, 0x00,
    0x84, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00,
    0x28, 0x00,
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0, 'I', 0, 'n', 0,
    't', 0, 'e', 0, 'r', 0, 'f', 0, 'a', 0, 'c', 0, 'e', 0, 'G', 0,
    'U', 0, 'I', 0, 'D', 0, 0, 0,
    0x4E, 0x00, 0x00, 0x00,
    '{', 0, '1', 0, 'D', 0, '4', 0, 'B', 0, '2', 0, '3', 0, '6', 0,
    '5', 0, '-', 0, '4', 0, '7', 0, '4', 0, '9', 0, '-', 0, '4', 0,
    '8', 0, 'E', 0, 'A', 0, '-', 0, 'B', 0, '3', 0, '8', 0, 'A', 0,
    '-', 0, '7', 0, 'C', 0, '6', 0, 'F', 0, 'D', 0, 'D', 0, 'D', 0,
    'D', 0, '7', 0, 'E', 0, '2', 0, '6', 0, '}', 0, 0, 0,
};

static const uint8_t *s_wcid_props_list[] = { s_wcid_props_mtp };

static struct usb_msosv1_descriptor s_msosv1_mtp = {
    .string = s_wcid_msos_str,
    .vendor_code = WCID_VENDOR_CODE,
    .compat_id = s_wcid_compat_mtp,
    .comp_id_property = s_wcid_props_list,
};

/* MS OS 1.0 WCID descriptors for ePass WebUSB (epm.iccmc.cc -> WINUSB + DeviceInterfaceGUIDs) */
static const uint8_t s_wcid_compat_epass[40] = {
    0x28, 0x00, 0x00, 0x00,
    0x00, 0x01, 0x04, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x01,
    'W', 'I', 'N', 'U', 'S', 'B', 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0,
};

/* REG_MULTI_SZ (type=7): "DeviceInterfaceGUIDs" = "{0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401}\0\0" */
static const uint8_t s_wcid_props_epass[146] = {
    0x92, 0x00, 0x00, 0x00, /* dwLength = 146 */
    0x00, 0x01,             /* bcdVersion = 1.00 */
    0x05, 0x00,             /* wIndex = 5 (Extended Properties) */
    0x01, 0x00,             /* wCount = 1 */
    0x88, 0x00, 0x00, 0x00, /* dwSize = 136 */
    0x07, 0x00, 0x00, 0x00, /* dwPropertyDataType = 7 (REG_MULTI_SZ) */
    0x2A, 0x00,             /* wPropertyNameLength = 42 */
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0, 'I', 0, 'n', 0,
    't', 0, 'e', 0, 'r', 0, 'f', 0, 'a', 0, 'c', 0, 'e', 0, 'G', 0,
    'U', 0, 'I', 0, 'D', 0, 's', 0, 0, 0,
    0x50, 0x00, 0x00, 0x00, /* dwPropertyDataLength = 80 */
    '{', 0, '0', 0, 'D', 0, '8', 0, 'E', 0, '9', 0, 'A', 0, '4', 0,
    '9', 0, '-', 0, '5', 0, 'D', 0, 'B', 0, '7', 0, '-', 0, '4', 0,
    'D', 0, '3', 0, '8', 0, '-', 0, '8', 0, '8', 0, 'A', 0, '0', 0,
    '-', 0, '5', 0, 'A', 0, '8', 0, 'C', 0, '5', 0, 'A', 0, '9', 0,
    'A', 0, '6', 0, '4', 0, '0', 0, '1', 0, '}', 0, 0, 0, 0, 0,
};

static const uint8_t *s_wcid_props_epass_list[] = { s_wcid_props_epass };

static struct usb_msosv1_descriptor s_msosv1_epass = {
    .string = s_wcid_msos_str,
    .vendor_code = WCID_VENDOR_CODE,
    .compat_id = s_wcid_compat_epass,
    .comp_id_property = s_wcid_props_epass_list,
};

static const uint8_t s_dev_desc_mtp[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, EPASS_USB_VID, EPASS_PID_MTP, 0x0100, 0x01)
};
static const uint8_t s_cfg_desc_mtp[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + MTP_DESCRIPTOR_LEN, 0x01, 0x01, USB_CONFIG_BUS_POWERED, 250),
    MTP_DESCRIPTOR_INIT(0x00, USB_EP_OUT, USB_EP_IN, USB_EP_INT, EPASS_BULK_MPS, 0x02),
};

static const uint8_t s_dev_desc_cdc[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01, EPASS_USB_VID, EPASS_PID_CDC, 0x0100, 0x01)
};
static const uint8_t s_cfg_desc_cdc[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + CDC_ACM_DESCRIPTOR_LEN, 0x02, 0x01, USB_CONFIG_BUS_POWERED, 250),
    CDC_ACM_DESCRIPTOR_INIT(0x00, USB_EP_INT, USB_EP_OUT, USB_EP_IN, EPASS_BULK_MPS, 0x02),
};

static const uint8_t s_dev_desc_rndis[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01, EPASS_USB_VID, EPASS_PID_RNDIS, 0x0100, 0x01)
};
static const uint8_t s_cfg_desc_rndis[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + CDC_RNDIS_DESCRIPTOR_LEN, 0x02, 0x01, USB_CONFIG_BUS_POWERED, 250),
    CDC_RNDIS_DESCRIPTOR_INIT(0x00, USB_EP_INT, USB_EP_OUT, USB_EP_IN, EPASS_BULK_MPS, 0x02),
};

static const uint8_t s_dev_desc_msc[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, EPASS_USB_VID, EPASS_PID_MSC, 0x0100, 0x01)
};
static const uint8_t s_cfg_desc_msc[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + MSC_DESCRIPTOR_LEN, 0x01, 0x01, USB_CONFIG_BUS_POWERED, 250),
    MSC_DESCRIPTOR_INIT(0x00, USB_EP_OUT, USB_EP_IN, EPASS_BULK_MPS, 0x02),
};

static const uint8_t s_dev_desc_epass[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, EPASS_USB_VID, EPASS_PID_EPASS, 0x0100, 0x01)
};
static const uint8_t s_cfg_desc_epass[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + 9 + 7 + 7, 0x01, 0x01, USB_CONFIG_BUS_POWERED, 250),
    /* Interface 0: Vendor Specific (0xFF/0x00/0x00), 2 Bulk endpoints */
    0x09, USB_DESCRIPTOR_TYPE_INTERFACE,
    0x00, 0x00, 0x02, 0xFF, 0x00, 0x00, 0x04,
    /* Bulk IN 0x81 */
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT,
    USB_EP_IN, USB_ENDPOINT_TYPE_BULK, WBVAL(EPASS_BULK_MPS), 0x00,
    /* Bulk OUT 0x02 */
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT,
    USB_EP_OUT, USB_ENDPOINT_TYPE_BULK, WBVAL(EPASS_BULK_MPS), 0x00,
};

/* Pure Composite HID: Interface 0 = FIDO2 CTAPHID, Interface 1 = Boot Keyboard (zero EPM/CDC/RNDIS/MTP) */
static const uint8_t s_fido_report_desc[34] = {
    0x06, 0xD0, 0xF1, /* Usage Page (FIDO Alliance 0xF1D0) */
    0x09, 0x01,       /* Usage (U2F/CTAP HID Authenticator) */
    0xA1, 0x01,       /* Collection (Application) */
    0x09, 0x20,       /*   Usage (Input Report Data) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00, /*   Logical Maximum (255) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x40,       /*   Report Count (64) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) */
    0x09, 0x21,       /*   Usage (Output Report Data) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00, /*   Logical Maximum (255) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x40,       /*   Report Count (64) */
    0x91, 0x02,       /*   Output (Data, Var, Abs) */
    0xC0              /* End Collection */
};

/* Standard 63-byte USB HID Boot Keyboard Report Descriptor */
static const uint8_t s_kbd_report_desc[63] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x06,       /* Usage (Keyboard) */
    0xA1, 0x01,       /* Collection (Application) */
    0x05, 0x07,       /*   Usage Page (Key Codes) */
    0x19, 0xE0,       /*   Usage Minimum (224) */
    0x29, 0xE7,       /*   Usage Maximum (231) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x08,       /*   Report Count (8) */
    0x81, 0x02,       /*   Input (Data, Var, Abs) - Modifier byte */
    0x95, 0x01,       /*   Report Count (1) */
    0x75, 0x08,       /*   Report Size (8) */
    0x81, 0x01,       /*   Input (Constant) - Reserved byte */
    0x95, 0x05,       /*   Report Count (5) */
    0x75, 0x01,       /*   Report Size (1) */
    0x05, 0x08,       /*   Usage Page (LEDs) */
    0x19, 0x01,       /*   Usage Minimum (1) */
    0x29, 0x05,       /*   Usage Maximum (5) */
    0x91, 0x02,       /*   Output (Data, Var, Abs) - LED report */
    0x95, 0x01,       /*   Report Count (1) */
    0x75, 0x03,       /*   Report Size (3) */
    0x91, 0x01,       /*   Output (Constant) - LED padding */
    0x95, 0x06,       /*   Report Count (6) */
    0x75, 0x08,       /*   Report Size (8) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x65,       /*   Logical Maximum (101) */
    0x05, 0x07,       /*   Usage Page (Key Codes) */
    0x19, 0x00,       /*   Usage Minimum (0) */
    0x29, 0x65,       /*   Usage Maximum (101) */
    0x81, 0x00,       /*   Input (Data, Array) - 6 Keycodes */
    0xC0              /* End Collection */
};

static const uint8_t s_dev_desc_fido[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, EPASS_USB_VID, EPASS_PID_FIDO, 0x0100, 0x01)
};
static const uint8_t s_cfg_desc_fido[] = {
    USB_CONFIG_DESCRIPTOR_INIT(9 + (9 + 9 + 7 + 7) + (9 + 9 + 7), 0x02, 0x01, USB_CONFIG_BUS_POWERED, 250),
    /* Interface 0: FIDO2 CTAPHID (0x03/0x00/0x00), 2 Interrupt endpoints */
    0x09, USB_DESCRIPTOR_TYPE_INTERFACE,
    0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x04,
    /* HID Descriptor (9 bytes) */
    0x09, HID_DESCRIPTOR_TYPE_HID,
    0x11, 0x01, 0x00, 0x01, HID_DESCRIPTOR_TYPE_HID_REPORT,
    WBVAL(sizeof(s_fido_report_desc)),
    /* Interrupt IN 0x81 (64B MPS, 5ms interval) */
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT,
    USB_FIDO_EP_IN, USB_ENDPOINT_TYPE_INTERRUPT, WBVAL(64), 0x05,
    /* Interrupt OUT 0x01 (64B MPS, 5ms interval) */
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT,
    USB_FIDO_EP_OUT, USB_ENDPOINT_TYPE_INTERRUPT, WBVAL(64), 0x05,
    /* Interface 1: HID Boot Keyboard (0x03/0x01/0x01), 1 Interrupt IN endpoint */
    0x09, USB_DESCRIPTOR_TYPE_INTERFACE,
    0x01, 0x00, 0x01, 0x03, 0x01, 0x01, 0x05,
    /* HID Descriptor (9 bytes) */
    0x09, HID_DESCRIPTOR_TYPE_HID,
    0x11, 0x01, 0x00, 0x01, HID_DESCRIPTOR_TYPE_HID_REPORT,
    WBVAL(sizeof(s_kbd_report_desc)),
    /* Interrupt IN 0x82 (8B MPS, 10ms interval) */
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT,
    USB_FIDO_KBD_EP_IN, USB_ENDPOINT_TYPE_INTERRUPT, WBVAL(8), 0x0A,
};

static const uint8_t s_dev_qual[] = {
    0x0A, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00
};

static const char *s_str_mtp[]   = { "\x09\x04", "Rhodes Island", "ArkEPass MTP",   "EPASS-RTOS-0001", "MTP" };
static const char *s_str_cdc[]   = { "\x09\x04", "Rhodes Island", "ArkEPass Shell", "EPASS-RTOS-0002", "CDC" };
static const char *s_str_rndis[] = { "\x09\x04", "Rhodes Island", "ArkEPass RNDIS", "EPASS-RTOS-0003", "RNDIS" };
static const char *s_str_msc[]   = { "\x09\x04", "Rhodes Island", "ArkEPass Disk",  "EPASS-RTOS-0004", "MSC" };
static char s_epass_serial_buf[24] = "EPASS-RTOS-0203";
static bool s_factory_serial_ready = false;
static const char *s_str_epass[] = { "\x09\x04", "Rhodes Island", "ArkEpass RTOS",  s_epass_serial_buf, "ePass USB Responder" };
static const char *s_str_fido[]  = { "\x09\x04", "Rhodes Island", "ArkEPass FIDO2 Key", s_epass_serial_buf, "CTAPHID", "FIDO Keyboard" };

static uint32_t usb_fnv1a32(const uint8_t *data, size_t len)
{
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619UL;
    }
    return h ? h : 0xA55A0203UL;
}

static void usb_service_refresh_epass_serial(void)
{
    /* 1. SPI-NAND factory OTP Unique ID (F1C100s/F1C200s has no hardware SID peripheral) */
    uint8_t uid[16];
    if (bsp_spinand_get_unique_id(uid)) {
        uint32_t h = usb_fnv1a32(uid, sizeof(uid));
        snprintf(s_epass_serial_buf, sizeof(s_epass_serial_buf), "EP-0203-%08lX", (unsigned long)h);
        s_factory_serial_ready = true;
        return;
    }

    /* 2. Fallback for SD-only boards without SPI-NAND: 128-bit SD card hardware CID */
    const mmc_card_info_t *mmc = bsp_mmc_get_info();
    if (mmc && mmc->present && (mmc->cid[0] | mmc->cid[1] | mmc->cid[2] | mmc->cid[3]) != 0U) {
        uint32_t h = usb_fnv1a32((const uint8_t *)mmc->cid, sizeof(mmc->cid));
        snprintf(s_epass_serial_buf, sizeof(s_epass_serial_buf), "EP-0203-%08lX", (unsigned long)h);
        s_factory_serial_ready = true;
        return;
    }

    /* 3. Non-suniv SoCs (e.g. D1s) with real hardware SID at 0x01C23800 */
    const plat_soc_info_t *soc = plat_soc_get_info();
    if (soc && soc->soc_id != EPASS_SOC_SUNIV_F1C100S && soc->soc_id != EPASS_SOC_SUNIV_F1C200S) {
        uint32_t sid[4] = {0};
        const volatile uint32_t *reg = (const volatile uint32_t *)(uintptr_t)0x01C23800UL;
        for (int i = 0; i < 4; i++) {
            sid[i] = reg[i];
        }
        if ((sid[0] | sid[1] | sid[2] | sid[3]) != 0U) {
            uint32_t h = usb_fnv1a32((const uint8_t *)sid, sizeof(sid));
            snprintf(s_epass_serial_buf, sizeof(s_epass_serial_buf), "EP-0203-%08lX", (unsigned long)h);
            s_factory_serial_ready = true;
            return;
        }
    }
}

static const uint8_t *dev_desc_cb(uint8_t speed)
{
    (void)speed;
    switch (s_mode) {
        case USB_SVC_MODE_MTP:    return s_dev_desc_mtp;
        case USB_SVC_MODE_SERIAL: return s_dev_desc_cdc;
        case USB_SVC_MODE_RNDIS:  return s_dev_desc_rndis;
        case USB_SVC_MODE_MSC:    return s_dev_desc_msc;
        case USB_SVC_MODE_EPASS:  return s_dev_desc_epass;
        case USB_SVC_MODE_FIDO:   return s_dev_desc_fido;
        default:                  return s_dev_desc_mtp;
    }
}

static const uint8_t *cfg_desc_cb(uint8_t speed)
{
    (void)speed;
    switch (s_mode) {
        case USB_SVC_MODE_MTP:    return s_cfg_desc_mtp;
        case USB_SVC_MODE_SERIAL: return s_cfg_desc_cdc;
        case USB_SVC_MODE_RNDIS:  return s_cfg_desc_rndis;
        case USB_SVC_MODE_MSC:    return s_cfg_desc_msc;
        case USB_SVC_MODE_EPASS:  return s_cfg_desc_epass;
        case USB_SVC_MODE_FIDO:   return s_cfg_desc_fido;
        default:                  return s_cfg_desc_mtp;
    }
}

static const uint8_t *qual_desc_cb(uint8_t speed) { (void)speed; return s_dev_qual; }

static const char *str_desc_cb(uint8_t speed, uint8_t idx)
{
    (void)speed;
    if (s_mode == USB_SVC_MODE_FIDO) {
        return (idx < 6U) ? s_str_fido[idx] : NULL;
    }
    if (idx >= 5U) return NULL;
    switch (s_mode) {
        case USB_SVC_MODE_MTP:    return s_str_mtp[idx];
        case USB_SVC_MODE_SERIAL: return s_str_cdc[idx];
        case USB_SVC_MODE_RNDIS:  return s_str_rndis[idx];
        case USB_SVC_MODE_MSC:    return s_str_msc[idx];
        case USB_SVC_MODE_EPASS:  return s_str_epass[idx];
        default:                  return s_str_mtp[idx];
    }
}

/* Minimal USB 2.0 BOS descriptor (5B BOS header + 7B USB 2.0 Extension, bmAttributes=0: no LPM) */
static const uint8_t s_bos_desc_bytes[] = {
    USB_BOS_HEADER_DESCRIPTOR_INIT(0x000C, 0x01),
    0x07, USB_DESCRIPTOR_TYPE_DEVICE_CAPABILITY, 0x02, 0x00, 0x00, 0x00, 0x00,
};

static const struct usb_bos_descriptor s_bos_desc = {
    .string = s_bos_desc_bytes,
    .string_len = sizeof(s_bos_desc_bytes),
};

static struct usb_descriptor s_usb_desc_mtp = {
    .device_descriptor_callback = dev_desc_cb,
    .config_descriptor_callback = cfg_desc_cb,
    .device_quality_descriptor_callback = qual_desc_cb,
    .string_descriptor_callback = str_desc_cb,
    .bos_descriptor = &s_bos_desc,
    .msosv1_descriptor = &s_msosv1_mtp,
};

static struct usb_descriptor s_usb_desc_epass = {
    .device_descriptor_callback = dev_desc_cb,
    .config_descriptor_callback = cfg_desc_cb,
    .device_quality_descriptor_callback = qual_desc_cb,
    .string_descriptor_callback = str_desc_cb,
    .bos_descriptor = &s_bos_desc,
    .msosv1_descriptor = &s_msosv1_epass,
};

static struct usb_descriptor s_usb_desc_std = {
    .device_descriptor_callback = dev_desc_cb,
    .config_descriptor_callback = cfg_desc_cb,
    .device_quality_descriptor_callback = qual_desc_cb,
    .string_descriptor_callback = str_desc_cb,
    .bos_descriptor = &s_bos_desc,
};

/* ============================================================================
 * MTP transport worker (Bulk OUT -> mtp_responder_on_rx -> Bulk IN)
 * ============================================================================ */

static mtp_responder_t  *s_mtp = NULL;
static SemaphoreHandle_t s_mtp_rx_sem = NULL;
static SemaphoreHandle_t s_mtp_tx_sem = NULL;
static TaskHandle_t      s_mtp_task = NULL;
static uint8_t           s_mtp_rx_buf[4096];
static volatile uint32_t s_mtp_rx_len = 0;
static volatile bool     s_mtp_rx_armed = false;
static volatile bool     s_mtp_reset_pending = false;

static void mtp_arm_rx_task(void)
{
    bool do_arm = false;
    taskENTER_CRITICAL();
    if (!s_mtp_rx_armed && s_mode == USB_SVC_MODE_MTP && s_configured && s_stack_active) {
        s_mtp_rx_armed = true;
        do_arm = true;
    }
    taskEXIT_CRITICAL();
    if (do_arm) {
        uint32_t want = mtp_responder_next_rx_size(s_mtp, sizeof(s_mtp_rx_buf), EPASS_BULK_MPS);
        if (usbd_ep_start_read(0, USB_EP_OUT, s_mtp_rx_buf, want) != 0) {
            taskENTER_CRITICAL();
            s_mtp_rx_armed = false;
            taskEXIT_CRITICAL();
        }
    }
}

static void mtp_dirty_handler(void *ctx)
{
    (void)ctx;
    printf("[usb/mtp] storage modified -> notifying reload\n");
    if (s_dirty_cb) {
        s_dirty_cb();
    }
}

static int mtp_usb_tx(void *ctx, const uint8_t *data, uint32_t len, bool end_of_transfer)
{
    (void)ctx;
    if (!s_configured || s_mode != USB_SVC_MODE_MTP || s_mtp_reset_pending) return -1;
    uint32_t off = 0;
    while (off < len) {
        if (!s_configured || s_mtp_reset_pending) return -1;
        uint32_t chunk = len - off;
        if (chunk > 4096U) chunk = 4096U;
        (void)xSemaphoreTake(s_mtp_tx_sem, 0);
        if (usbd_ep_start_write(0, USB_EP_IN, data + off, chunk) != 0) {
            return -1;
        }
        if (xSemaphoreTake(s_mtp_tx_sem, pdMS_TO_TICKS(5000)) != pdTRUE ||
            !s_configured || s_mtp_reset_pending) {
            return -1;
        }
        off += chunk;
    }
    if (end_of_transfer && len > 0U && (len % EPASS_BULK_MPS) == 0U) {
        if (!s_configured || s_mtp_reset_pending) return -1;
        (void)xSemaphoreTake(s_mtp_tx_sem, 0);
        (void)usbd_ep_start_write(0, USB_EP_IN, NULL, 0);
        (void)xSemaphoreTake(s_mtp_tx_sem, pdMS_TO_TICKS(1500));
    }
    return 0;
}

static void mtp_ep_out_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep;
    s_mtp_rx_armed = false;
    s_mtp_rx_len = nbytes;
    BaseType_t woken = pdFALSE;
    if (s_mtp_rx_sem) {
        xSemaphoreGiveFromISR(s_mtp_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void mtp_ep_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep; (void)nbytes;
    BaseType_t woken = pdFALSE;
    if (s_mtp_tx_sem) {
        xSemaphoreGiveFromISR(s_mtp_tx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static int mtp_class_req_handler(uint8_t busid, struct usb_setup_packet *setup,
                                 uint8_t **data, uint32_t *len)
{
    (void)busid;
    /* MTP class-specific control requests: Cancel (0x64), Reset (0x66), GetDeviceStatus (0x67) */
    static uint8_t status_ok[4] = { 0x04, 0x00, 0x01, 0x20 }; /* len=4, OK=0x2001 */
    if (setup->bRequest == 0x67U) {
        *data = status_ok;
        *len = sizeof(status_ok);
        return 0;
    }
    if (setup->bRequest == 0x64U || setup->bRequest == 0x66U) {
        /* Defer session reset to worker task (never touch FatFs/free inside USB ISR!) */
        s_mtp_reset_pending = true;
        BaseType_t woken = pdFALSE;
        if (s_mtp_tx_sem) xSemaphoreGiveFromISR(s_mtp_tx_sem, &woken);
        if (s_mtp_rx_sem) xSemaphoreGiveFromISR(s_mtp_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
        *len = 0;
        return 0;
    }
    return -1;
}

static void mtp_notify_handler(uint8_t busid, uint8_t event, void *arg)
{
    (void)busid; (void)arg;
    if (event == USBD_EVENT_CONFIGURED) {
        s_mtp_rx_armed = true;
        if (usbd_ep_start_read(0, USB_EP_OUT, s_mtp_rx_buf, EPASS_BULK_MPS) != 0) {
            s_mtp_rx_armed = false;
        }
    } else if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED) {
        /* Never call FatFs/free from USB ISR; abort any in-flight TX and defer reset to task */
        s_mtp_rx_armed = false;
        s_mtp_reset_pending = true;
        BaseType_t woken = pdFALSE;
        if (s_mtp_tx_sem) xSemaphoreGiveFromISR(s_mtp_tx_sem, &woken);
        if (s_mtp_rx_sem) xSemaphoreGiveFromISR(s_mtp_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void mtp_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(s_mtp_rx_sem, portMAX_DELAY) == pdTRUE) {
            if (s_mtp_reset_pending) {
                s_mtp_reset_pending = false;
                if (s_mtp) mtp_responder_reset_session(s_mtp);
            }
            uint32_t n = s_mtp_rx_len;
            s_mtp_rx_len = 0U;
            if (s_mode == USB_SVC_MODE_MTP && s_mtp && n > 0U && !s_mtp_reset_pending) {
                mtp_responder_on_rx(s_mtp, s_mtp_rx_buf, n);
            }
            if (s_mtp_reset_pending) {
                s_mtp_reset_pending = false;
                if (s_mtp) mtp_responder_reset_session(s_mtp);
            }
            mtp_arm_rx_task();
        }
    }
}

/* ============================================================================
 * ePass WebUSB ("SAPE" v1) transport worker (epm.iccmc.cc, 0x1D6B:0x0203)
 * ============================================================================ */

static epm_responder_t  *s_epm = NULL;
static SemaphoreHandle_t s_epm_rx_sem = NULL;
static SemaphoreHandle_t s_epm_tx_sem = NULL;
static TaskHandle_t      s_epm_task = NULL;
/* Dynamically sized per-frame Bulk OUT reads (64B header probe, up to 4 KiB payload chunks) */
static uint8_t           s_epm_rx_buf[4096];
static volatile uint32_t s_epm_rx_len = 0;
static volatile bool     s_epm_rx_armed = false;
static volatile bool     s_epm_reset_pending = false;

static void epm_arm_rx_task(void)
{
    bool do_arm = false;
    taskENTER_CRITICAL();
    if (!s_epm_rx_armed && s_mode == USB_SVC_MODE_EPASS && s_configured && s_stack_active) {
        s_epm_rx_armed = true;
        do_arm = true;
    }
    taskEXIT_CRITICAL();
    if (do_arm) {
        uint32_t want = epm_responder_next_rx_size(s_epm, sizeof(s_epm_rx_buf), EPASS_BULK_MPS);
        if (usbd_ep_start_read(0, USB_EP_OUT, s_epm_rx_buf, want) != 0) {
            taskENTER_CRITICAL();
            s_epm_rx_armed = false;
            taskEXIT_CRITICAL();
        }
    }
}

static void epm_dirty_handler(void *ctx)
{
    (void)ctx;
    printf("[usb/epass] storage modified -> notifying reload\n");
    if (s_dirty_cb) {
        s_dirty_cb();
    }
}

static uint64_t epm_now_ms(void *ctx)
{
    (void)ctx;
    return bsp_timer_get_us64() / 1000ULL;
}

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} epm_cli_cap_t;

static void epm_cli_out_cb(const char *s, void *ctx)
{
    epm_cli_cap_t *c = (epm_cli_cap_t *)ctx;
    if (!c || !s || c->len >= c->cap) return;
    size_t n = strlen(s);
    if (n > c->cap - c->len) n = c->cap - c->len;
    memcpy(c->buf + c->len, s, n);
    c->len += n;
}

static int epm_cli_exec(void *ctx, const char *cmd, char *out_buf, size_t out_cap, size_t *out_len)
{
    (void)ctx;
    if (!cmd || !out_buf || out_cap == 0U) return -1;
    epm_cli_cap_t cap = { out_buf, out_cap, 0U };

    /* Small POSIX shims commonly probed by ePass Web Manager / pyhost */
    if (strncmp(cmd, "uname", 5) == 0) {
        epm_cli_out_cb("FreeRTOS ArkEPass 11.3.3 armv5tejl F1C200s\n", &cap);
        if (out_len) *out_len = cap.len;
        return 0;
    }

    cli_shell_process_line(cmd, epm_cli_out_cb, &cap);
    if (out_len) *out_len = cap.len;
    return 0;
}

/* IMPORTANT: Never send trailing ZLP on Bulk IN per PROTOCOL.md §9.1 */
static int epm_usb_tx(void *ctx, const uint8_t *data, uint32_t len)
{
    (void)ctx;
    if (!s_configured || s_mode != USB_SVC_MODE_EPASS || s_epm_reset_pending) return -1;
    uint32_t off = 0;
    while (off < len) {
        if (!s_configured || s_epm_reset_pending) return -1;
        uint32_t chunk = len - off;
        if (chunk > 4096U) chunk = 4096U;
        (void)xSemaphoreTake(s_epm_tx_sem, 0);
        if (usbd_ep_start_write(0, USB_EP_IN, data + off, chunk) != 0) {
            return -1;
        }
        if (xSemaphoreTake(s_epm_tx_sem, pdMS_TO_TICKS(5000)) != pdTRUE ||
            !s_configured || s_epm_reset_pending) {
            return -1;
        }
        off += chunk;
    }
    return 0;
}

static void epm_ep_out_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep;
    s_epm_rx_armed = false;
    s_epm_rx_len = nbytes;
    BaseType_t woken = pdFALSE;
    if (s_epm_rx_sem) {
        xSemaphoreGiveFromISR(s_epm_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void epm_ep_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep; (void)nbytes;
    BaseType_t woken = pdFALSE;
    if (s_epm_tx_sem) {
        xSemaphoreGiveFromISR(s_epm_tx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void epm_notify_handler(uint8_t busid, uint8_t event, void *arg)
{
    (void)busid; (void)arg;
    if (event == USBD_EVENT_CONFIGURED) {
        s_epm_rx_armed = true;
        if (usbd_ep_start_read(0, USB_EP_OUT, s_epm_rx_buf, EPASS_BULK_MPS) != 0) {
            s_epm_rx_armed = false;
        }
    } else if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED) {
        /* Never call FatFs/free inside USB ISR! Wake any blocked TX and defer reset to task */
        s_epm_rx_armed = false;
        s_epm_reset_pending = true;
        BaseType_t woken = pdFALSE;
        if (s_epm_tx_sem) xSemaphoreGiveFromISR(s_epm_tx_sem, &woken);
        if (s_epm_rx_sem) xSemaphoreGiveFromISR(s_epm_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void epm_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(s_epm_rx_sem, portMAX_DELAY) == pdTRUE) {
            if (s_epm_reset_pending) {
                s_epm_reset_pending = false;
                if (s_epm) epm_responder_reset(s_epm);
            }
            uint32_t n = s_epm_rx_len;
            s_epm_rx_len = 0U;
            if (s_mode == USB_SVC_MODE_EPASS && s_epm && n > 0U && !s_epm_reset_pending) {
                epm_responder_on_rx(s_epm, s_epm_rx_buf, n);
            }
            if (s_epm_reset_pending) {
                s_epm_reset_pending = false;
                if (s_epm) epm_responder_reset(s_epm);
            }
            epm_arm_rx_task();
        }
    }
}

/* ============================================================================
 * CDC-ACM Virtual Serial CLI bridge
 * ============================================================================ */

static SemaphoreHandle_t s_cdc_rx_sem = NULL;
static SemaphoreHandle_t s_cdc_tx_sem = NULL;
static TaskHandle_t      s_cdc_task = NULL;
static uint8_t           s_cdc_rx_buf[256];
static volatile uint32_t s_cdc_rx_len = 0;
static char              s_cdc_line[256];
static size_t            s_cdc_line_len = 0;

static void cdc_tx_bytes(const char *s, size_t len)
{
    if (!s_configured || s_mode != USB_SVC_MODE_SERIAL || !s || len == 0U) return;
    size_t off = 0;
    while (off < len) {
        uint32_t chunk = (uint32_t)(len - off);
        if (chunk > EPASS_BULK_MPS) chunk = EPASS_BULK_MPS;
        (void)xSemaphoreTake(s_cdc_tx_sem, 0);
        if (usbd_ep_start_write(0, USB_EP_IN, (const uint8_t *)(s + off), chunk) != 0) break;
        if (xSemaphoreTake(s_cdc_tx_sem, pdMS_TO_TICKS(250)) != pdTRUE) break;
        off += chunk;
    }
}

static void cdc_cli_out(const char *s, void *ctx)
{
    (void)ctx;
    if (!s) return;
    size_t len = strlen(s);
    char tmp[128];
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) {
            if (o + 2U >= sizeof(tmp)) { cdc_tx_bytes(tmp, o); o = 0; }
            tmp[o++] = '\r';
        }
        if (o + 1U >= sizeof(tmp)) { cdc_tx_bytes(tmp, o); o = 0; }
        tmp[o++] = s[i];
    }
    if (o > 0U) cdc_tx_bytes(tmp, o);
}

static void cdc_ep_out_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep;
    s_cdc_rx_len = nbytes;
    BaseType_t woken = pdFALSE;
    if (s_cdc_rx_sem) {
        xSemaphoreGiveFromISR(s_cdc_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void cdc_ep_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep; (void)nbytes;
    BaseType_t woken = pdFALSE;
    if (s_cdc_tx_sem) {
        xSemaphoreGiveFromISR(s_cdc_tx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void cdc_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(s_cdc_rx_sem, portMAX_DELAY) == pdTRUE) {
            uint32_t n = s_cdc_rx_len;
            if (s_mode == USB_SVC_MODE_SERIAL && n > 0U) {
                for (uint32_t i = 0; i < n; i++) {
                    char c = (char)s_cdc_rx_buf[i];
                    if (c == '\r' || c == '\n') {
                        cdc_tx_bytes("\r\n", 2);
                        if (s_cdc_line_len > 0U) {
                            s_cdc_line[s_cdc_line_len] = '\0';
                            cli_shell_process_line(s_cdc_line, cdc_cli_out, NULL);
                            s_cdc_line_len = 0U;
                        }
                        cdc_tx_bytes("epass-usb> ", 11);
                    } else if (c == '\b' || c == 0x7F) {
                        if (s_cdc_line_len > 0U) {
                            s_cdc_line_len--;
                            cdc_tx_bytes("\b \b", 3);
                        }
                    } else if (c >= 0x20 && c < 0x7F && s_cdc_line_len + 1U < sizeof(s_cdc_line)) {
                        s_cdc_line[s_cdc_line_len++] = c;
                        cdc_tx_bytes(&c, 1);
                    }
                }
            }
            if (s_mode == USB_SVC_MODE_SERIAL && s_configured) {
                (void)usbd_ep_start_read(0, USB_EP_OUT, s_cdc_rx_buf, sizeof(s_cdc_rx_buf));
            }
        }
    }
}

/* ============================================================================
 * RNDIS callbacks (LwIP bridge)
 * ============================================================================ */

static uint8_t s_rndis_host_mac[6] = { 0x02, 0xE5, 0x50, 0x00, 0x01, 0x02 };

void usbd_rndis_data_recv_done(uint32_t len)
{
    (void)len;
    net_service_notify_rx_from_isr();
}

void usbd_rndis_data_send_done(uint32_t len)
{
    (void)len;
    net_service_notify_tx_done_from_isr();
}

/* ============================================================================
 * MSC callbacks (exposes SD card if present, else 256 KiB RAM disk)
 * ============================================================================ */

#define MSC_RAM_BLOCKS 512U /* 256 KiB */
static uint8_t *s_msc_ram_disk = NULL;

void usbd_msc_get_cap(uint8_t busid, uint8_t lun, uint32_t *block_num, uint32_t *block_size)
{
    (void)busid; (void)lun;
    *block_size = 512U;
    const mmc_card_info_t *ci = bsp_mmc_get_info();
    if (ci && ci->present && ci->sector_count > 0U) {
        *block_num = ci->sector_count;
    } else {
        if (!s_msc_ram_disk) {
            s_msc_ram_disk = (uint8_t *)calloc(MSC_RAM_BLOCKS, 512U);
        }
        *block_num = MSC_RAM_BLOCKS;
    }
}

int usbd_msc_sector_read(uint8_t busid, uint8_t lun, uint32_t sector, uint8_t *buffer, uint32_t length)
{
    (void)busid; (void)lun;
    uint32_t count = length / 512U;
    const mmc_card_info_t *ci = bsp_mmc_get_info();
    if (ci && ci->present && ci->sector_count > 0U) {
        return (bsp_mmc_read_blocks(sector, count, buffer) == 0) ? 0 : -1;
    }
    if (!s_msc_ram_disk || sector + count > MSC_RAM_BLOCKS) return -1;
    memcpy(buffer, s_msc_ram_disk + (size_t)sector * 512U, length);
    return 0;
}

int usbd_msc_sector_write(uint8_t busid, uint8_t lun, uint32_t sector, uint8_t *buffer, uint32_t length)
{
    (void)busid; (void)lun;
    uint32_t count = length / 512U;
    const mmc_card_info_t *ci = bsp_mmc_get_info();
    if (ci && ci->present && ci->sector_count > 0U) {
        return (bsp_mmc_write_blocks(sector, count, buffer) == 0) ? 0 : -1;
    }
    if (!s_msc_ram_disk || sector + count > MSC_RAM_BLOCKS) return -1;
    memcpy(s_msc_ram_disk + (size_t)sector * 512U, buffer, length);
    return 0;
}

/* ============================================================================
 * FIDO2 CTAPHID transport (pure 64-byte HID Interrupt IN 0x81 / OUT 0x01)
 * ============================================================================ */

#define USB_FIDO_RX_Q_DEPTH 16U

static QueueHandle_t     s_fido_rx_q = NULL;
static SemaphoreHandle_t s_fido_tx_sem = NULL;
static SemaphoreHandle_t s_fido_kbd_tx_sem = NULL;
static uint8_t           s_fido_rx_buf[64];
static uint8_t           s_fido_tx_buf[64];
static uint8_t           s_fido_kbd_tx_buf[8];

static void fido_ep_out_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep;
    BaseType_t woken = pdFALSE;
    if (s_mode == USB_SVC_MODE_FIDO && s_fido_rx_q && nbytes > 0U) {
        uint8_t pkt[64];
        memset(pkt, 0, sizeof(pkt));
        uint32_t cp = (nbytes > 64U) ? 64U : nbytes;
        memcpy(pkt, s_fido_rx_buf, cp);
        (void)xQueueSendFromISR(s_fido_rx_q, pkt, &woken);
    }
    if (s_mode == USB_SVC_MODE_FIDO && s_configured && s_stack_active) {
        (void)usbd_ep_start_read(0, USB_FIDO_EP_OUT, s_fido_rx_buf, 64U);
    }
    portYIELD_FROM_ISR(woken);
}

static void fido_ep_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep; (void)nbytes;
    BaseType_t woken = pdFALSE;
    if (s_fido_tx_sem) {
        xSemaphoreGiveFromISR(s_fido_tx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

bool usb_fido_rx_pop(uint8_t out_pkt[64], uint32_t timeout_ms)
{
    if (!out_pkt || !s_fido_rx_q) return false;
    return xQueueReceive(s_fido_rx_q, out_pkt, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

int usb_fido_tx_packet(const uint8_t pkt[64], uint32_t timeout_ms)
{
    if (!pkt || !s_configured || s_mode != USB_SVC_MODE_FIDO || !s_fido_tx_sem) {
        return -1;
    }
    memcpy(s_fido_tx_buf, pkt, 64U);
    (void)xSemaphoreTake(s_fido_tx_sem, 0);
    if (usbd_ep_start_write(0, USB_FIDO_EP_IN, s_fido_tx_buf, 64U) != 0) {
        return -1;
    }
    if (xSemaphoreTake(s_fido_tx_sem, pdMS_TO_TICKS(timeout_ms ? timeout_ms : 1000U)) != pdTRUE ||
        !s_configured || s_mode != USB_SVC_MODE_FIDO) {
        return -1;
    }
    return 0;
}

static void fido_kbd_ep_in_cb(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid; (void)ep; (void)nbytes;
    BaseType_t woken = pdFALSE;
    if (s_fido_kbd_tx_sem) {
        xSemaphoreGiveFromISR(s_fido_kbd_tx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static bool ascii_to_hid_key(char ch, uint8_t *out_mod, uint8_t *out_key)
{
    /* Standard US-QWERTY HID Usage Table (0x20..0x7E) */
    uint8_t mod = 0;
    uint8_t key = 0;
    if (ch >= 'a' && ch <= 'z') {
        key = (uint8_t)(0x04 + (ch - 'a'));
    } else if (ch >= 'A' && ch <= 'Z') {
        mod = 0x02; /* Left Shift */
        key = (uint8_t)(0x04 + (ch - 'A'));
    } else if (ch >= '1' && ch <= '9') {
        key = (uint8_t)(0x1E + (ch - '1'));
    } else if (ch == '0') {
        key = 0x27;
    } else {
        switch (ch) {
        case ' ':  key = 0x2C; break;
        case '!':  mod = 0x02; key = 0x1E; break;
        case '@':  mod = 0x02; key = 0x1F; break;
        case '#':  mod = 0x02; key = 0x20; break;
        case '$':  mod = 0x02; key = 0x21; break;
        case '%':  mod = 0x02; key = 0x22; break;
        case '^':  mod = 0x02; key = 0x23; break;
        case '&':  mod = 0x02; key = 0x24; break;
        case '*':  mod = 0x02; key = 0x25; break;
        case '(':  mod = 0x02; key = 0x26; break;
        case ')':  mod = 0x02; key = 0x27; break;
        case '-':  key = 0x2D; break;
        case '_':  mod = 0x02; key = 0x2D; break;
        case '=':  key = 0x2E; break;
        case '+':  mod = 0x02; key = 0x2E; break;
        case '[':  key = 0x2F; break;
        case '{':  mod = 0x02; key = 0x2F; break;
        case ']':  key = 0x30; break;
        case '}':  mod = 0x02; key = 0x30; break;
        case '\\': key = 0x31; break;
        case '|':  mod = 0x02; key = 0x31; break;
        case ';':  key = 0x33; break;
        case ':':  mod = 0x02; key = 0x33; break;
        case '\'': key = 0x34; break;
        case '"':  mod = 0x02; key = 0x34; break;
        case '`':  key = 0x35; break;
        case '~':  mod = 0x02; key = 0x35; break;
        case ',':  key = 0x36; break;
        case '<':  mod = 0x02; key = 0x36; break;
        case '.':  key = 0x37; break;
        case '>':  mod = 0x02; key = 0x37; break;
        case '/':  key = 0x38; break;
        case '?':  mod = 0x02; key = 0x38; break;
        default:   return false;
        }
    }
    *out_mod = mod;
    *out_key = key;
    return true;
}

static int fido_kbd_send_report(uint8_t mod, uint8_t key)
{
    if (!s_configured || s_mode != USB_SVC_MODE_FIDO || !s_fido_kbd_tx_sem) {
        return -1;
    }
    memset(s_fido_kbd_tx_buf, 0, sizeof(s_fido_kbd_tx_buf));
    s_fido_kbd_tx_buf[0] = mod;
    s_fido_kbd_tx_buf[2] = key;
    (void)xSemaphoreTake(s_fido_kbd_tx_sem, 0);
    if (usbd_ep_start_write(0, USB_FIDO_KBD_EP_IN, s_fido_kbd_tx_buf, sizeof(s_fido_kbd_tx_buf)) != 0) {
        return -1;
    }
    if (xSemaphoreTake(s_fido_kbd_tx_sem, pdMS_TO_TICKS(500)) != pdTRUE ||
        !s_configured || s_mode != USB_SVC_MODE_FIDO) {
        return -1;
    }
    return 0;
}

static void fido_kbd_zeroize_buf(void)
{
    volatile uint8_t *vp = s_fido_kbd_tx_buf;
    for (size_t i = 0; i < sizeof(s_fido_kbd_tx_buf); i++) {
        vp[i] = 0U;
    }
}

static int fido_kbd_tap_key(uint8_t mod, uint8_t key, uint32_t post_release_ms)
{
    if (fido_kbd_send_report(mod, key) != 0) return -1;
    vTaskDelay(pdMS_TO_TICKS(8));
    if (fido_kbd_send_report(0, 0) != 0) return -1;
    vTaskDelay(pdMS_TO_TICKS(post_release_ms ? post_release_ms : 8U));
    return 0;
}

int usb_fido_kbd_type_ascii(const char *str, bool press_enter)
{
    if (!str || !s_configured || s_mode != USB_SVC_MODE_FIDO || !s_fido_kbd_tx_sem) {
        return -1;
    }
    int rc = 0;
    for (const char *p = str; *p; p++) {
        if (*p == '\r') {
            continue;
        }
        if (*p == '\t') {
            if (fido_kbd_tap_key(0, 0x2B, 120U) != 0) { rc = -1; break; }
            continue;
        }
        if (*p == '\n') {
            if (fido_kbd_tap_key(0, 0x28, 8U) != 0) { rc = -1; break; }
            continue;
        }
        uint8_t mod = 0, key = 0;
        if (!ascii_to_hid_key(*p, &mod, &key)) {
            continue;
        }
        if (fido_kbd_tap_key(mod, key, 8U) != 0) { rc = -1; break; }
    }
    if (rc == 0 && press_enter) {
        if (fido_kbd_tap_key(0, 0x28, 8U) != 0) {
            rc = -1;
        }
    }
    fido_kbd_zeroize_buf();
    return rc;
}

int usb_fido_kbd_type_login(const char *username, const char *password, bool press_enter)
{
    if (!s_configured || s_mode != USB_SVC_MODE_FIDO || !s_fido_kbd_tx_sem) {
        return -1;
    }
    int rc = 0;
    if (username && username[0]) {
        rc = usb_fido_kbd_type_ascii(username, false);
    }
    if (rc == 0) {
        rc = fido_kbd_tap_key(0, 0x2B, 120U); /* KEY_TAB + 120 ms focus settle */
    }
    if (rc == 0 && password && password[0]) {
        rc = usb_fido_kbd_type_ascii(password, press_enter);
    } else if (rc == 0 && press_enter) {
        rc = fido_kbd_tap_key(0, 0x28, 8U);
    }
    fido_kbd_zeroize_buf();
    return rc;
}

/* ============================================================================
 * Common USB event handler & mode switching
 * ============================================================================ */

static struct usbd_interface s_intf0;
static struct usbd_interface s_intf1;
static struct usbd_endpoint  s_ep_out_desc;
static struct usbd_endpoint  s_ep_in_desc;
static struct usbd_endpoint  s_ep_kbd_in_desc;

static void usb_event_cb(uint8_t busid, uint8_t event)
{
    (void)busid;
    switch (event) {
        case USBD_EVENT_RESET:
            s_configured = false;
            if (s_mode == USB_SVC_MODE_RNDIS) net_service_set_active(false);
            break;
        case USBD_EVENT_DISCONNECTED:
            s_configured = false;
            if (s_mode == USB_SVC_MODE_RNDIS) net_service_set_active(false);
            break;
        case USBD_EVENT_CONFIGURED:
            s_configured = true;
            if (s_mode == USB_SVC_MODE_SERIAL) {
                s_cdc_line_len = 0;
                (void)usbd_ep_start_read(0, USB_EP_OUT, s_cdc_rx_buf, sizeof(s_cdc_rx_buf));
            } else if (s_mode == USB_SVC_MODE_RNDIS) {
                net_service_set_active(true);
            } else if (s_mode == USB_SVC_MODE_FIDO) {
                (void)usbd_ep_start_read(0, USB_FIDO_EP_OUT, s_fido_rx_buf, 64U);
            }
            break;
        default:
            break;
    }
}

static void start_mode_locked(usb_svc_mode_t mode)
{
    s_mode = mode;
    s_configured = false;

    if (mode == USB_SVC_MODE_NONE) {
        net_service_set_active(false);
        printf("[usb] mode -> NONE (charge-only)\n");
        return;
    }

    memset(&s_intf0, 0, sizeof(s_intf0));
    memset(&s_intf1, 0, sizeof(s_intf1));

    if (mode == USB_SVC_MODE_MTP) {
        if (!s_mtp) {
            s_mtp = (mtp_responder_t *)calloc(1, sizeof(*s_mtp));
        }
        s_mtp_rx_armed = false;
        s_mtp_reset_pending = false;
        mtp_storage_ops_t stor;
        if (vfs_storage_is_sd_mounted()) {
            mtp_fatfs_storage_init(&stor, "0:", "EPASS-SD", false);
        } else if (vfs_storage_is_nand_mounted() && !vfs_storage_is_nand_read_only()) {
            mtp_fatfs_storage_init(&stor, "1:", "EPASS-NAND", false);
        } else {
            mtp_ram_storage_init(&stor);
        }
        mtp_responder_init(s_mtp, &stor, mtp_usb_tx, NULL, mtp_dirty_handler, NULL);

        s_intf0.class_interface_handler = mtp_class_req_handler;
        s_intf0.notify_handler = mtp_notify_handler;
        s_ep_out_desc.ep_addr = USB_EP_OUT;
        s_ep_out_desc.ep_cb = mtp_ep_out_cb;
        s_ep_in_desc.ep_addr = USB_EP_IN;
        s_ep_in_desc.ep_cb = mtp_ep_in_cb;

        usbd_desc_register(0, &s_usb_desc_mtp);
        usbd_add_interface(0, &s_intf0);
        usbd_add_endpoint(0, &s_ep_out_desc);
        usbd_add_endpoint(0, &s_ep_in_desc);
    } else if (mode == USB_SVC_MODE_SERIAL) {
        s_ep_out_desc.ep_addr = USB_EP_OUT;
        s_ep_out_desc.ep_cb = cdc_ep_out_cb;
        s_ep_in_desc.ep_addr = USB_EP_IN;
        s_ep_in_desc.ep_cb = cdc_ep_in_cb;

        usbd_desc_register(0, &s_usb_desc_std);
        usbd_add_interface(0, usbd_cdc_acm_init_intf(0, &s_intf0));
        usbd_add_interface(0, usbd_cdc_acm_init_intf(0, &s_intf1));
        usbd_add_endpoint(0, &s_ep_out_desc);
        usbd_add_endpoint(0, &s_ep_in_desc);
    } else if (mode == USB_SVC_MODE_RNDIS) {
        net_service_init(s_rndis_host_mac);
        usbd_desc_register(0, &s_usb_desc_std);
        usbd_add_interface(0, usbd_rndis_init_intf(&s_intf0, USB_EP_OUT, USB_EP_IN, USB_EP_INT, s_rndis_host_mac));
        usbd_add_interface(0, usbd_rndis_init_intf(&s_intf1, USB_EP_OUT, USB_EP_IN, USB_EP_INT, s_rndis_host_mac));
    } else if (mode == USB_SVC_MODE_MSC) {
        usbd_desc_register(0, &s_usb_desc_std);
        usbd_add_interface(0, usbd_msc_init_intf(0, &s_intf0, USB_EP_OUT, USB_EP_IN));
    } else if (mode == USB_SVC_MODE_EPASS) {
        if (!s_epm) {
            s_epm = (epm_responder_t *)calloc(1, sizeof(*s_epm));
        } else {
            epm_responder_deinit(s_epm);
        }
        s_epm_rx_armed = false;
        s_epm_reset_pending = false;
        epm_storage_ops_t stor;
        epm_fatfs_storage_init(&stor);
        epm_responder_init(s_epm, &stor,
                           epm_usb_tx, NULL,
                           epm_dirty_handler, NULL,
                           epm_cli_exec, NULL,
                           epm_now_ms, NULL);

        s_intf0.notify_handler = epm_notify_handler;
        s_ep_out_desc.ep_addr = USB_EP_OUT;
        s_ep_out_desc.ep_cb = epm_ep_out_cb;
        s_ep_in_desc.ep_addr = USB_EP_IN;
        s_ep_in_desc.ep_cb = epm_ep_in_cb;

        usb_service_refresh_epass_serial();
        usbd_desc_register(0, &s_usb_desc_epass);
        usbd_add_interface(0, &s_intf0);
        usbd_add_endpoint(0, &s_ep_out_desc);
        usbd_add_endpoint(0, &s_ep_in_desc);
    } else if (mode == USB_SVC_MODE_FIDO) {
        if (s_fido_rx_q) {
            (void)xQueueReset(s_fido_rx_q);
        }
        s_ep_out_desc.ep_addr = USB_FIDO_EP_OUT;
        s_ep_out_desc.ep_cb = fido_ep_out_cb;
        s_ep_in_desc.ep_addr = USB_FIDO_EP_IN;
        s_ep_in_desc.ep_cb = fido_ep_in_cb;
        s_ep_kbd_in_desc.ep_addr = USB_FIDO_KBD_EP_IN;
        s_ep_kbd_in_desc.ep_cb = fido_kbd_ep_in_cb;

        usb_service_refresh_epass_serial();
        usbd_desc_register(0, &s_usb_desc_std);
        usbd_add_interface(0, usbd_hid_init_intf(0, &s_intf0, s_fido_report_desc, sizeof(s_fido_report_desc)));
        usbd_add_interface(0, usbd_hid_init_intf(0, &s_intf1, s_kbd_report_desc, sizeof(s_kbd_report_desc)));
        usbd_add_endpoint(0, &s_ep_out_desc);
        usbd_add_endpoint(0, &s_ep_in_desc);
        usbd_add_endpoint(0, &s_ep_kbd_in_desc);
    }

    (void)usbd_initialize(0, SUNIV_MUSB_BASE, usb_event_cb);
    s_stack_active = true;
    printf("[usb] mode -> %s (VID=0x%04X PID=0x%04X serial=%s)\n",
           usb_service_mode_name(mode), EPASS_USB_VID,
           mode == USB_SVC_MODE_MTP ? EPASS_PID_MTP :
           mode == USB_SVC_MODE_SERIAL ? EPASS_PID_CDC :
           mode == USB_SVC_MODE_RNDIS ? EPASS_PID_RNDIS :
           mode == USB_SVC_MODE_EPASS ? EPASS_PID_EPASS :
           mode == USB_SVC_MODE_FIDO ? EPASS_PID_FIDO : EPASS_PID_MSC,
           usb_service_get_serial());
}

void usb_service_init(usb_svc_mode_t initial_mode, usb_dirty_notify_fn_t dirty_cb)
{
    s_dirty_cb = dirty_cb;
    usb_service_refresh_epass_serial();
    if (!s_mode_mtx) {
        s_mode_mtx = xSemaphoreCreateMutex();
    }
    if (!s_mtp_rx_sem) {
        s_mtp_rx_sem = xSemaphoreCreateBinary();
        s_mtp_tx_sem = xSemaphoreCreateBinary();
        /* Priority 5 (above mediaplayer Prio 4) so USB RPCs respond immediately during video decode */
        (void)xTaskCreate(mtp_worker_task, "usb_mtp", 4096, NULL, 5, &s_mtp_task);
    }
    if (!s_cdc_rx_sem) {
        s_cdc_rx_sem = xSemaphoreCreateBinary();
        s_cdc_tx_sem = xSemaphoreCreateBinary();
        (void)xTaskCreate(cdc_worker_task, "usb_cdc", 6144, NULL, 4, &s_cdc_task);
    }
    if (!s_epm_rx_sem) {
        s_epm_rx_sem = xSemaphoreCreateBinary();
        s_epm_tx_sem = xSemaphoreCreateBinary();
        (void)xTaskCreate(epm_worker_task, "usb_epm", 6144, NULL, 5, &s_epm_task);
    }
    if (!s_fido_rx_q) {
        s_fido_rx_q = xQueueCreate(USB_FIDO_RX_Q_DEPTH, 64U);
        s_fido_tx_sem = xSemaphoreCreateBinary();
        s_fido_kbd_tx_sem = xSemaphoreCreateBinary();
    }
    (void)usb_service_set_mode(initial_mode);
}

int usb_service_set_mode(usb_svc_mode_t mode)
{
    if (mode > USB_SVC_MODE_FIDO) return -1;
    if (s_mode_mtx) xSemaphoreTake(s_mode_mtx, portMAX_DELAY);

    if (s_stack_active) {
        net_service_set_active(false);
        if (s_mode == USB_SVC_MODE_MTP && s_mtp) {
            mtp_responder_reset_session(s_mtp);
        } else if (s_mode == USB_SVC_MODE_EPASS && s_epm) {
            epm_responder_reset(s_epm);
        }
        (void)usbd_deinitialize(0);
        s_stack_active = false;
        s_configured = false;
        vTaskDelay(pdMS_TO_TICKS(150));
    }

    start_mode_locked(mode);

    if (s_mode_mtx) xSemaphoreGive(s_mode_mtx);
    return 0;
}

typedef struct {
    usb_svc_mode_t mode;
    uint32_t       delay_ms;
} usb_mode_async_req_t;

static volatile bool s_async_switch_busy = false;

static void usb_mode_async_task(void *arg)
{
    usb_mode_async_req_t *req = (usb_mode_async_req_t *)arg;
    if (req) {
        if (req->delay_ms > 0U) {
            vTaskDelay(pdMS_TO_TICKS(req->delay_ms));
        }
        (void)usb_service_set_mode(req->mode);
        free(req);
    }
    s_async_switch_busy = false;
    vTaskDelete(NULL);
}

int usb_service_set_mode_async(usb_svc_mode_t mode, uint32_t delay_ms)
{
    if (mode > USB_SVC_MODE_FIDO) return -1;
    if (mode == s_mode && s_stack_active) return 0;
    if (s_async_switch_busy) return -2;
    usb_mode_async_req_t *req = (usb_mode_async_req_t *)malloc(sizeof(*req));
    if (!req) return -3;
    req->mode = mode;
    req->delay_ms = delay_ms;
    s_async_switch_busy = true;
    if (xTaskCreate(usb_mode_async_task, "usb_sw", 1024, req, 3, NULL) != pdPASS) {
        s_async_switch_busy = false;
        free(req);
        return -4;
    }
    return 0;
}

usb_svc_mode_t usb_service_get_mode(void) { return s_mode; }
bool usb_service_is_configured(void) { return s_configured; }

int usb_service_enter_temp_rndis(usb_svc_mode_t *saved_mode)
{
    usb_svc_mode_t prev = usb_service_get_mode();
    if (saved_mode) {
        *saved_mode = prev;
    }
    if (prev == USB_SVC_MODE_RNDIS) {
        return 0;
    }
    printf("[usb] temp switch %s -> RNDIS (will restore on app exit)\n",
           usb_service_mode_name(prev));
    return usb_service_set_mode(USB_SVC_MODE_RNDIS);
}

int usb_service_enter_temp_fido(usb_svc_mode_t *saved_mode)
{
    usb_svc_mode_t prev = usb_service_get_mode();
    if (saved_mode) {
        *saved_mode = prev;
    }
    if (prev == USB_SVC_MODE_FIDO) {
        return 0;
    }
    printf("[usb] temp switch %s -> FIDO2 CTAPHID (air-gapped, will restore on exit)\n",
           usb_service_mode_name(prev));
    return usb_service_set_mode(USB_SVC_MODE_FIDO);
}

void usb_service_restore_temp_mode(usb_svc_mode_t saved_mode)
{
    if (saved_mode > USB_SVC_MODE_FIDO) {
        return;
    }
    usb_svc_mode_t cur = usb_service_get_mode();
    if ((cur == USB_SVC_MODE_RNDIS || cur == USB_SVC_MODE_FIDO) && saved_mode != cur) {
        printf("[usb] restore temp %s -> %s\n",
               usb_service_mode_name(cur), usb_service_mode_name(saved_mode));
        (void)usb_service_set_mode(saved_mode);
    }
}

bool usb_service_is_transfer_active(void)
{
    if (s_mode == USB_SVC_MODE_EPASS && s_epm && epm_responder_is_busy(s_epm)) {
        return true;
    }
    if (s_mode == USB_SVC_MODE_MTP && s_mtp && mtp_responder_is_busy(s_mtp)) {
        return true;
    }
    return false;
}

bool usb_service_is_upload_active(void)
{
    if (s_mode == USB_SVC_MODE_EPASS && s_epm && epm_responder_has_active_upload(s_epm)) {
        return true;
    }
    if (s_mode == USB_SVC_MODE_MTP && s_mtp && mtp_responder_is_busy(s_mtp)) {
        return true;
    }
    return false;
}

/* Phase C4: MUSB FRAME register (SOF counter @ +0x0C) disconnect/replug detection */
#define MUSB_FRAME_REG (SUNIV_MUSB_BASE + 0x0CUL)

int usb_service_poll_frame_link(void)
{
    static uint16_t s_last_frame = 0;
    static uint64_t s_last_change_us = 0;
    static bool     s_was_connected = false;

    if (!s_stack_active || s_mode == USB_SVC_MODE_NONE) {
        s_was_connected = false;
        return 0;
    }

    uint64_t now = bsp_timer_get_us64();
    uint16_t frame = (uint16_t)(*(volatile uint16_t *)(uintptr_t)MUSB_FRAME_REG & 0x07FFU);

    if (frame != s_last_frame) {
        s_last_frame = frame;
        s_last_change_us = now;
        if (!s_was_connected && s_configured) {
            s_was_connected = true;
            return 1; /* Cable replugged & enumerated */
        }
        return 0;
    }

    /* No SOF advance for 1.5 s: may be USB Selective Suspend (WinUSB) or cable unplug.
     * IMPORTANT: Do NOT clear s_configured here; CherryUSB hardware RESET/DISCONNECTED owns
     * s_configured so WinUSB/WebUSB wakes cleanly from Selective Suspend without losing TX! */
    if (s_configured && s_last_change_us != 0ULL && (now - s_last_change_us) > 1500000ULL) {
        if (s_was_connected) {
            s_was_connected = false;
            return -1; /* SOF paused / suspended */
        }
    }
    return 0;
}

const char *usb_service_get_serial(void)
{
    switch (s_mode) {
        case USB_SVC_MODE_MTP:    return s_str_mtp[3];
        case USB_SVC_MODE_SERIAL: return s_str_cdc[3];
        case USB_SVC_MODE_RNDIS:  return s_str_rndis[3];
        case USB_SVC_MODE_MSC:    return s_str_msc[3];
        case USB_SVC_MODE_EPASS:  return usb_service_get_factory_serial();
        case USB_SVC_MODE_FIDO:   return usb_service_get_factory_serial();
        default:                  return "";
    }
}

const char *usb_service_get_factory_serial(void)
{
    if (!s_factory_serial_ready) {
        usb_service_refresh_epass_serial();
    }
    return s_epass_serial_buf;
}

const char *usb_service_mode_name(usb_svc_mode_t mode)
{
    switch (mode) {
        case USB_SVC_MODE_MTP:    return "MTP";
        case USB_SVC_MODE_SERIAL: return "CDC-ACM";
        case USB_SVC_MODE_RNDIS:  return "RNDIS";
        case USB_SVC_MODE_NONE:   return "NONE";
        case USB_SVC_MODE_MSC:    return "MSC";
        case USB_SVC_MODE_EPASS:  return "EPASS";
        case USB_SVC_MODE_FIDO:   return "FIDO2";
        default:                  return "UNKNOWN";
    }
}
