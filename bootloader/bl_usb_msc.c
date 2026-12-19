#include "bl_usb_msc.h"
#include "bl_diskio.h"
#include "bsp_timer.h"
#include "bsp_usb.h"
#include "ff.h"
#include "suniv_regs.h"
#include "usbd_core.h"
#include "usbd_msc.h"
#include <stdio.h>
#include <string.h>

#define BL_USB_VID      0x1D6B
#define BL_USB_PID_MSC  0x0104
#define BL_EP_IN        0x81
#define BL_EP_OUT       0x02

#ifdef CONFIG_USB_HS
#define BL_BULK_MPS     512
#else
#define BL_BULK_MPS     64
#endif

static volatile bool     s_active = false;
static volatile bool     s_stack_registered = false;
static volatile bool     s_configured = false;
static volatile uint32_t s_write_sectors = 0U;
static volatile uint64_t s_last_write_us = 0ULL;
static struct usbd_interface s_msc_intf;
static FATFS             s_ram_fs;

static const uint8_t s_dev_desc[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, BL_USB_VID, BL_USB_PID_MSC, 0x0100, 0x01)
};

static const uint8_t s_cfg_desc[] = {
    USB_CONFIG_DESCRIPTOR_INIT(USB_SIZEOF_CONFIG_DESC + MSC_DESCRIPTOR_LEN, 0x01, 0x01,
                               USB_CONFIG_BUS_POWERED, 250),
    MSC_DESCRIPTOR_INIT(0x00, BL_EP_OUT, BL_EP_IN, BL_BULK_MPS, 0x00),
};

static const char *s_str_descs[] = {
    (const char[]){ 0x09, 0x04 },
    "Rhodes Island",
    "ArkEPass Bootloader (EPASS-BOOT)",
    "EPASS-BL-0001",
};

static const uint8_t s_dev_qual[] = {
    0x0A, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x01, 0x00
};

static const uint8_t *desc_dev_cb(uint8_t speed) { (void)speed; return s_dev_desc; }
static const uint8_t *desc_cfg_cb(uint8_t speed) { (void)speed; return s_cfg_desc; }
static const uint8_t *desc_qual_cb(uint8_t speed) { (void)speed; return s_dev_qual; }
static const char *desc_str_cb(uint8_t speed, uint8_t index)
{
    (void)speed;
    if (index < (sizeof(s_str_descs) / sizeof(s_str_descs[0]))) {
        return s_str_descs[index];
    }
    return NULL;
}

static const struct usb_descriptor s_bl_desc = {
    .device_descriptor_callback = desc_dev_cb,
    .config_descriptor_callback = desc_cfg_cb,
    .other_speed_descriptor_callback = desc_cfg_cb,
    .device_quality_descriptor_callback = desc_qual_cb,
    .string_descriptor_callback = desc_str_cb,
};

static void bl_usb_event_cb(uint8_t busid, uint8_t event)
{
    (void)busid;
    if (event == USBD_EVENT_CONFIGURED) {
        s_configured = true;
    } else if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED) {
        s_configured = false;
    }
}

void usbd_msc_get_cap(uint8_t busid, uint8_t lun, uint32_t *block_num, uint32_t *block_size)
{
    (void)busid; (void)lun;
    *block_size = BL_RAMDISK_SECTOR_SIZE;
    *block_num  = BL_RAMDISK_SECTOR_COUNT;
}

int usbd_msc_sector_read(uint8_t busid, uint8_t lun, uint32_t sector, uint8_t *buffer, uint32_t length)
{
    (void)busid; (void)lun;
    uint32_t count = length / BL_RAMDISK_SECTOR_SIZE;
    if (sector + count > BL_RAMDISK_SECTOR_COUNT) return -1;
    memcpy(buffer, bl_diskio_ramdisk_ptr() + (size_t)sector * BL_RAMDISK_SECTOR_SIZE, length);
    return 0;
}

int usbd_msc_sector_write(uint8_t busid, uint8_t lun, uint32_t sector, uint8_t *buffer, uint32_t length)
{
    (void)busid; (void)lun;
    uint32_t count = length / BL_RAMDISK_SECTOR_SIZE;
    if (sector + count > BL_RAMDISK_SECTOR_COUNT) return -1;
    memcpy(bl_diskio_ramdisk_ptr() + (size_t)sector * BL_RAMDISK_SECTOR_SIZE, buffer, length);
    s_write_sectors += count;
    s_last_write_us = bsp_timer_get_us64();
    return 0;
}

int bl_usb_msc_start(const char *info_txt)
{
    static uint8_t s_work[4096];
    bl_usb_msc_stop();
    bl_diskio_ramdisk_clear();

    MKFS_PARM opt = { FM_FAT | FM_SFD, 0, 0, 0, 0 };
    if (f_mkfs("2:", &opt, s_work, sizeof(s_work)) != FR_OK) {
        return -1;
    }
    if (f_mount(&s_ram_fs, "2:", 1) != FR_OK) {
        return -2;
    }
    (void)f_setlabel("2:EPASS-BOOT");

    FIL fil;
    UINT bw = 0;
    if (info_txt && f_open(&fil, "2:/INFO.TXT", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        (void)f_write(&fil, info_txt, (UINT)strlen(info_txt), &bw);
        f_close(&fil);
    }
    static const char readme[] =
        "ArkEPass Bootloader Rescue Drive (EPASS-BOOT)\r\n"
        "=============================================\r\n"
        "Drag and drop a valid .epu (epass-universal.epu) or .epfw file\r\n"
        "into the root of this drive.\r\n"
        "The Bootloader will automatically verify CRC32 & SoC ID,\r\n"
        "flash it safely to SPI-NAND, verify readback, and reboot!\r\n";
    if (f_open(&fil, "2:/README.TXT", FA_CREATE_ALWAYS | FA_WRITE) == FR_OK) {
        (void)f_write(&fil, readme, (UINT)strlen(readme), &bw);
        f_close(&fil);
    }
    (void)f_mount(NULL, "2:", 0);

    s_configured = false;
    s_write_sectors = 0U;
    s_last_write_us = 0ULL;

    bsp_usb_hw_init();
    if (!s_stack_registered) {
        usbd_desc_register(0, &s_bl_desc);
        usbd_add_interface(0, usbd_msc_init_intf(0, &s_msc_intf, BL_EP_OUT, BL_EP_IN));
        usbd_initialize(0, SUNIV_MUSB_BASE, bl_usb_event_cb);
        s_stack_registered = true;
    } else {
        /* Re-init MUSB device controller cleanly without deleting CherryUSB's MSC worker semaphore */
        extern int usb_dc_init(uint8_t busid);
        (void)usb_dc_init(0);
    }
    s_active = true;
    return 0;
}

void bl_usb_msc_stop(void)
{
    if (!s_active) return;
    /* Detach USB PHY & mask MUSB IRQ cleanly; avoid usbd_deinitialize() deleting the
     * semaphore while CherryUSB's MSC worker task is blocked waiting on it. */
    bsp_usb_hw_deinit();
    s_active = false;
    s_configured = false;
}

bool bl_usb_msc_is_configured(void) { return s_configured; }
uint32_t bl_usb_msc_write_sectors(void) { return s_write_sectors; }

uint32_t bl_usb_msc_idle_ms(void)
{
    if (s_last_write_us == 0ULL) return 0U;
    uint64_t now = bsp_timer_get_us64();
    if (now <= s_last_write_us) return 0U;
    return (uint32_t)((now - s_last_write_us) / 1000ULL);
}

void bl_usb_msc_reset_write_stats(void)
{
    s_write_sectors = 0U;
    s_last_write_us = 0ULL;
}

static bool has_fw_ext(const char *name)
{
    size_t len = strlen(name);
    if (len < 5U) return false;
    const char *ext4 = name + len - 4U;
    const char *ext5 = name + len - 5U;
    if ((ext4[0] == '.') &&
        ((ext4[1] == 'e' || ext4[1] == 'E') &&
         (ext4[2] == 'p' || ext4[2] == 'P') &&
         (ext4[3] == 'u' || ext4[3] == 'U'))) {
        return true;
    }
    if ((ext5[0] == '.') &&
        ((ext5[1] == 'e' || ext5[1] == 'E') &&
         (ext5[2] == 'p' || ext5[2] == 'P') &&
         (ext5[3] == 'f' || ext5[3] == 'F') &&
         (ext5[4] == 'w' || ext5[4] == 'W'))) {
        return true;
    }
    return false;
}

bool bl_usb_msc_find_uploaded_image(char *out_path, uint32_t out_sz, uint32_t *out_bytes)
{
    if (f_mount(&s_ram_fs, "2:", 1) != FR_OK) {
        return false;
    }
    DIR dir;
    FILINFO fno;
    bool found = false;
    if (f_opendir(&dir, "2:/") == FR_OK) {
        while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
            if (fno.fattrib & AM_DIR) continue;
            if (fno.fname[0] == '.') continue;
            if (fno.fsize < 1024U) continue;
            if (has_fw_ext(fno.fname)) {
                snprintf(out_path, out_sz, "2:/%s", fno.fname);
                if (out_bytes) *out_bytes = (uint32_t)fno.fsize;
                found = true;
                break;
            }
        }
        f_closedir(&dir);
    }
    if (!found) {
        (void)f_mount(NULL, "2:", 0);
    }
    return found;
}
