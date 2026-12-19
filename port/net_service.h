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
void net_service_format_summary(char *buf, size_t sz);

#ifdef __cplusplus
}
#endif

#endif /* NET_SERVICE_H */
