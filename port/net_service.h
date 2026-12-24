#ifndef NET_SERVICE_H
#define NET_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     active;
    bool     link_up;
    char     ip_str[20];
    char     peer_ip_str[20];
    uint32_t rx_packets;
    uint32_t tx_packets;
    uint32_t telnet_clients;
    uint32_t http_requests;
} net_status_t;

void net_service_init(const uint8_t host_mac[6]);
void net_service_set_active(bool active);
void net_service_notify_rx_from_isr(void);
void net_service_notify_tx_done_from_isr(void);
void net_service_get_status(net_status_t *out);
bool net_service_is_busy(void);
void net_service_format_summary(char *buf, size_t sz);

/* Dual-netif Wi-Fi (wl0 + LwIP DHCP Client) integration */
typedef int (*net_wifi_tx_fn_t)(const uint8_t *eth_frame, uint16_t len, void *ctx);
void net_service_wifi_register(const uint8_t mac[6], net_wifi_tx_fn_t tx_fn, void *ctx);
void net_service_wifi_set_link(bool up);
void net_service_wifi_rx_eth(const uint8_t *eth_frame, uint16_t len);
bool net_service_wifi_get_ip(char *ip_buf, size_t ip_sz, char *gw_buf, size_t gw_sz);

/* UDP :9001 callback for PC Performance Monitor telemetry */
typedef void (*net_udp_rx_cb_t)(const uint8_t *data, uint16_t len,
                                uint32_t src_ip_be, uint16_t src_port, void *ctx);
void net_service_set_pcmon_cb(net_udp_rx_cb_t cb, void *ctx);

/* TCP :9000 high-throughput stream channel for USB Screen Casting */
#define NET_CAST_TCP_PORT   9000U
#define NET_PCMON_UDP_PORT  9001U
#define NET_TUNNEL_TCP_PORT 9002U

int  net_cast_start(void);
void net_cast_stop(void);
bool net_cast_is_connected(void);
int  net_cast_recv(uint8_t *dst, size_t max_len, uint32_t timeout_ms);
int  net_cast_send_ctrl(const uint8_t *data, size_t len);

/* Blocking multi-channel (2 concurrent slots) outbound TCP client (thread-safe over NO_SYS LwIP) */
#define NET_TCP_MAX_CH 2

int  net_tcp_connect_ch(int ch, const char *host_or_ip, uint16_t port, uint32_t timeout_ms);
int  net_tunnel_acquire_ch(int ch, uint32_t timeout_ms);
int  net_tcp_send_ch(int ch, const uint8_t *data, size_t len, uint32_t timeout_ms);
int  net_tcp_recv_ch(int ch, uint8_t *buf, size_t max_len, uint32_t timeout_ms);
size_t net_tcp_rx_avail_ch(int ch);
void net_tcp_close_ch(int ch);

int  net_tcp_connect(const char *host_or_ip, uint16_t port, uint32_t timeout_ms);
int  net_tunnel_acquire(uint32_t timeout_ms);
bool net_tunnel_has_peer(void);
int  net_tcp_send(const uint8_t *data, size_t len, uint32_t timeout_ms);
int  net_tcp_recv(uint8_t *buf, size_t max_len, uint32_t timeout_ms);
void net_tcp_close(void);

#ifdef __cplusplus
}
#endif

#endif /* NET_SERVICE_H */
