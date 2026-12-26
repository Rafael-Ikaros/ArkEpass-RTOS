#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* WSM PHY bands */
#define XR819_BAND_2_4G                 0U
#define XR819_BAND_5G                   1U

/* WSM transmit rates */
#define XR819_RATE_1M                   0U
#define XR819_RATE_2M                   1U
#define XR819_RATE_5_5M                 2U
#define XR819_RATE_11M                  3U
#define XR819_RATE_6M                   6U
#define XR819_RATE_12M                  8U
#define XR819_RATE_24M                  10U
#define XR819_RATE_54M                  13U
#define XR819_RATE_HT_6_5M              14U
#define XR819_RATE_HT_65M               21U

/* WSM join / PM / key constants */
#define XR819_JOIN_MODE_IBSS            0U
#define XR819_JOIN_MODE_BSS             1U
#define XR819_JOIN_PREAMBLE_LONG        0U
#define XR819_JOIN_PREAMBLE_SHORT       1U

#define XR819_PSM_ACTIVE                0U
#define XR819_PSM_PS                    1U
#define XR819_PSM_FAST_PS               0x81U

#define XR819_KEY_TYPE_WEP_DEFAULT      0U
#define XR819_KEY_TYPE_WEP_PAIRWISE     1U
#define XR819_KEY_TYPE_TKIP_GROUP       2U
#define XR819_KEY_TYPE_TKIP_PAIRWISE    3U
#define XR819_KEY_TYPE_AES_GROUP        4U
#define XR819_KEY_TYPE_AES_PAIRWISE     5U

/* WSM RX encryption status in flags[2:0] */
#define XR819_RX_ENC_MASK(flags)        ((flags) & 0x07U)
#define XR819_RX_ENC_NONE               0U
#define XR819_RX_ENC_WEP                1U
#define XR819_RX_ENC_TKIP               2U
#define XR819_RX_ENC_AES                3U

/* WSM MIB IDs */
#define XR819_MIB_DOT11_SLOT_TIME       0x0003U
#define XR819_MIB_DOT11_TX_POWER        0x0006U
#define XR819_MIB_TEMPLATE_FRAME        0x1002U
#define XR819_MIB_RX_FILTER             0x1003U
#define XR819_MIB_BEACON_FILTER_ENABLE  0x1005U
#define XR819_MIB_OPERATIONAL_PM        0x1006U
#define XR819_MIB_BEACON_WAKEUP_PERIOD  0x1007U
#define XR819_MIB_BLOCK_ACK_POLICY      0x100EU
#define XR819_MIB_SET_ASSOC_MODE        0x1010U
#define XR819_MIB_SET_ASSOCIATION_MODE  0x1010U
#define XR819_MIB_TX_RATE_RETRY_POLICY  0x1016U
#define XR819_MIB_PROTECTED_MGMT_POLICY 0x1020U
#define XR819_MIB_USE_MULTI_TX_CONF     0x1024U
#define XR819_MIB_KEEP_ALIVE_PERIOD     0x1025U
#define XR819_MIB_DISABLE_BSSID_FILTER  0x1026U

/* WSM_ASSOCIATION_MODE flags (0x1010) */
#define XR819_ASSOC_MODE_USE_PREAMBLE_TYPE      0x01U
#define XR819_ASSOC_MODE_USE_HT_MODE            0x02U
#define XR819_ASSOC_MODE_USE_BASIC_RATE_SET     0x04U
#define XR819_ASSOC_MODE_USE_MPDU_START_SPACING 0x08U
#define XR819_ASSOC_MODE_SNOOP_ASSOC_FRAMES     0x10U

/* WSM events (0x0805) */
#define XR819_EVENT_ERROR               0U
#define XR819_EVENT_BSS_LOST            1U
#define XR819_EVENT_BSS_REGAINED        2U

typedef struct {
    bool     ready;
    uint16_t num_inp_ch_bufs;
    uint16_t size_inp_ch_buf;
    uint16_t hw_id;
    uint16_t hw_sub_id;
    uint16_t fw_cap;
    uint16_t fw_type;
    uint16_t fw_api_ver;
    uint16_t fw_build;
    uint16_t fw_ver;
    char     fw_label[130];
    uint32_t dpll_val;
    uint32_t tx_frames;
    uint32_t tx_confirms;
    uint32_t rx_frames;
    uint32_t bh_errors;
    uint32_t tx_failures;
    uint32_t cmd_timeouts;
} xr819_caps_t;

typedef struct {
    uint32_t status;
    uint16_t channel;
    uint8_t  rx_rate;
    int8_t   rssi_dbm;
    uint32_t flags;
    uint8_t  if_id;
} xr819_rx_meta_t;

typedef struct __attribute__((packed)) {
    uint8_t  type;
    uint8_t  entry_index;
    uint16_t reserved;
    union __attribute__((packed)) {
        struct __attribute__((packed)) {
            uint8_t  peer_addr[6];
            uint16_t reserved;
            uint8_t  aes_key[16];
        } aes_pairwise;
        struct __attribute__((packed)) {
            uint8_t  aes_key[16];
            uint8_t  key_id;
            uint8_t  reserved[3];
            uint8_t  rx_seq_counter[8];
        } aes_group;
        uint8_t raw[40];
    } u;
} xr819_wsm_add_key_t;

typedef struct {
    uint8_t  mode;
    uint8_t  band;
    uint16_t channel;
    uint8_t  bssid[6];
    uint16_t atim_window;
    uint8_t  preamble_type;
    uint8_t  probe_for_join;
    uint8_t  dtim_period;
    uint8_t  flags;
    uint32_t ssid_len;
    uint8_t  ssid[32];
    uint32_t beacon_interval;
    uint32_t basic_rate_set;
} xr819_wsm_join_t;

typedef void (*xr819_rx_cb_t)(const xr819_rx_meta_t *meta,
                              const uint8_t *frame, size_t len, void *ctx);
typedef void (*xr819_scan_done_cb_t)(uint32_t status, uint8_t num_ch, void *ctx);
typedef void (*xr819_event_cb_t)(uint32_t event_id, uint32_t event_data, void *ctx);

/* Bring up SDIO, download boot/fw/sdd, start BH task (prio 5), complete WSM startup & config */
int  xr819_hif_init(const uint8_t mac_addr[6]);
void xr819_hif_deinit(void);
bool xr819_hif_is_ready(void);
bool xr819_hif_is_busy(void);
void xr819_hif_get_caps(xr819_caps_t *out);

void xr819_hif_set_callbacks(xr819_rx_cb_t rx_cb,
                             xr819_scan_done_cb_t scan_cb,
                             xr819_event_cb_t event_cb,
                             void *ctx);

/* WSM control & data APIs */
int  xr819_wsm_write_mib(uint16_t mib_id, const void *data, size_t len, uint8_t if_id);
int  xr819_wsm_reset(bool reset_stats, uint8_t if_id);
int  xr819_wsm_set_template_frame(uint8_t frame_type, uint8_t rate,
                                  const uint8_t *frame, size_t len, uint8_t if_id);
int  xr819_wsm_scan(const uint16_t *channels, uint8_t num_ch,
                    const char *ssid, size_t ssid_len, uint8_t if_id);
int  xr819_wsm_stop_scan(uint8_t if_id);
int  xr819_wsm_join(const xr819_wsm_join_t *arg, uint8_t if_id);
int  xr819_wsm_set_bss_params(uint8_t beacon_lost_cnt, uint16_t aid,
                              uint32_t operational_rate_set, uint8_t if_id);
int  xr819_wsm_set_association_mode(uint8_t flags, uint8_t preamble_type,
                                    uint32_t basic_rate_set, uint8_t if_id);
int  xr819_wsm_set_beacon_wakeup_period(uint8_t dtim_period, uint16_t listen_interval,
                                        uint8_t if_id);
int  xr819_wsm_set_pm(uint8_t pm_mode, uint8_t if_id);
int  xr819_wsm_add_key(const xr819_wsm_add_key_t *key, uint8_t if_id);
int  xr819_wsm_remove_key(uint8_t entry_index, uint8_t if_id);
int  xr819_wsm_configure_sta_defaults(uint8_t if_id);

/* Queue a raw 802.11 frame for WSM TX (0x0004) */
int  xr819_wsm_tx_80211(const uint8_t *frame, size_t len,
                        uint8_t rate_id, uint8_t policy_idx, uint8_t if_id);

#ifdef __cplusplus
}
#endif
