#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_STA_MAX_SCAN_APS   32U

typedef enum {
    WIFI_SEC_OPEN      = 0,
    WIFI_SEC_WEP       = 1,
    WIFI_SEC_WPA_TKIP  = 2,
    WIFI_SEC_WPA2_PSK  = 3,
} wifi_sec_t;

typedef struct {
    char       ssid[33];
    uint8_t    bssid[6];
    uint8_t    channel;
    int8_t     rssi;
    uint16_t   beacon_int;
    uint16_t   cap_info;
    wifi_sec_t sec;
} wifi_ap_info_t;

typedef enum {
    WIFI_STATE_DOWN        = 0,
    WIFI_STATE_IDLE        = 1,
    WIFI_STATE_SCANNING    = 2,
    WIFI_STATE_JOINING     = 3,
    WIFI_STATE_HANDSHAKING = 4,
    WIFI_STATE_CONNECTED   = 5,
} wifi_state_t;

typedef struct {
    wifi_state_t state;
    bool         hw_ready;
    uint8_t      mac[6];
    char         ssid[33];
    uint8_t      bssid[6];
    uint8_t      channel;
    int8_t       rssi;
    wifi_sec_t   sec;
    uint16_t     aid;
    uint32_t     tx_data_pkts;
    uint32_t     rx_data_pkts;
    uint32_t     eapol_rx_pkts;
    uint32_t     eapol_tx_pkts;
    uint32_t     bss_lost_cnt;
    uint32_t     deauth_cnt;
    uint32_t     hard_reset_cnt;
} wifi_sta_status_t;

/* Probe & initialize XR819 hardware + register LwIP wl0 netif */
int  wifi_sta_probe(void);

/* Active 2.4 GHz scan (channels 1..13); returns number of APs stored or <0 on error */
int  wifi_sta_scan(wifi_ap_info_t *out_aps, size_t max_aps, uint32_t timeout_ms);

/* Join an Open or WPA2-PSK (AES-CCMP) network; pass NULL or "" for Open */
int  wifi_sta_join(const char *ssid, const char *password, uint32_t timeout_ms);

/* Disconnect from current AP and take wl0 link down */
int  wifi_sta_disconnect(void);

/* Spawn a one-shot low-priority background task to auto-join saved syscfg Wi-Fi */
void wifi_sta_start_auto_connect_task(void);

void wifi_sta_get_status(wifi_sta_status_t *out);
bool wifi_sta_is_active(void);
const char *wifi_sec_name(wifi_sec_t sec);
const char *wifi_state_name(wifi_state_t st);

#ifdef __cplusplus
}
#endif
