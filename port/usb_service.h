#ifndef USB_SERVICE_H
#define USB_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Matches ui_enums.h usb_mode_t (0..3) + MSC (4) + ePass WebUSB (5) + FIDO2 CTAPHID (6) */
typedef enum {
    USB_SVC_MODE_MTP    = 0,
    USB_SVC_MODE_SERIAL = 1,
    USB_SVC_MODE_RNDIS  = 2,
    USB_SVC_MODE_NONE   = 3,
    USB_SVC_MODE_MSC    = 4,
    USB_SVC_MODE_EPASS  = 5,
    USB_SVC_MODE_FIDO   = 6,
} usb_svc_mode_t;

typedef void (*usb_dirty_notify_fn_t)(void);

void usb_service_init(usb_svc_mode_t initial_mode, usb_dirty_notify_fn_t dirty_cb);
int  usb_service_set_mode(usb_svc_mode_t mode);
int  usb_service_set_mode_async(usb_svc_mode_t mode, uint32_t delay_ms);
usb_svc_mode_t usb_service_get_mode(void);
int  usb_service_enter_temp_rndis(usb_svc_mode_t *saved_mode);
int  usb_service_enter_temp_fido(usb_svc_mode_t *saved_mode);
void usb_service_restore_temp_mode(usb_svc_mode_t saved_mode);
bool usb_fido_rx_pop(uint8_t out_pkt[64], uint32_t timeout_ms);
int  usb_fido_tx_packet(const uint8_t pkt[64], uint32_t timeout_ms);
int  usb_fido_kbd_type_ascii(const char *str, bool press_enter);
int  usb_fido_kbd_type_login(const char *username, const char *password, bool press_enter);
const char *usb_service_mode_name(usb_svc_mode_t mode);
const char *usb_service_get_serial(void);
const char *usb_service_get_factory_serial(void);
bool usb_service_is_configured(void);
bool usb_service_is_transfer_active(void);
bool usb_service_is_upload_active(void);

/* Phase C4: Poll MUSB FRAME register (SOF) to detect real cable unplug/replug.
 * Returns -1 on cable disconnect, +1 on cable replug, 0 steady. */
int  usb_service_poll_frame_link(void);

#ifdef __cplusplus
}
#endif

#endif /* USB_SERVICE_H */
