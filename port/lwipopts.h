#ifndef LWIPOPTS_H
#define LWIPOPTS_H

/* Bare-metal polling LwIP driven by dedicated FreeRTOS net_service task */
#define NO_SYS                          1
#define LWIP_SOCKET                     0
#define LWIP_NETCONN                    0
#define SYS_LIGHTWEIGHT_PROT            0

#define MEM_ALIGNMENT                   4
#define MEM_SIZE                        (128 * 1024)
#ifdef EPASS_BIGSCREEN_LITE
#define MEMP_NUM_PBUF                   96
#else
#define MEMP_NUM_PBUF                   64
#endif
#define MEMP_NUM_UDP_PCB                10
#define MEMP_NUM_TCP_PCB                16
#define MEMP_NUM_TCP_PCB_LISTEN         8
#define MEMP_NUM_TCP_SEG                64
#ifdef EPASS_BIGSCREEN_LITE
#define PBUF_POOL_SIZE                  96
#else
#define PBUF_POOL_SIZE                  64
#endif
#define PBUF_POOL_BUFSIZE               1600

#define LWIP_IPV4                       1
#define LWIP_IP_ACCEPT_UDP_PORT(dst_port) (((dst_port) == PP_NTOHS(67)) || ((dst_port) == PP_NTOHS(68)))
#define LWIP_IPV6                       0
#define LWIP_ARP                        1
#define LWIP_ETHERNET                   1
#define LWIP_ICMP                       1
#define LWIP_UDP                        1
#define LWIP_TCP                        1
#define LWIP_DHCP                       1
#define LWIP_DHCP_DOES_ACD_CHECK        0
#define LWIP_ACD                        0
#define LWIP_DNS                        1
#define DNS_TABLE_SIZE                  4
#define DNS_MAX_NAME_LENGTH             128
#define LWIP_RAW                        0
#define LWIP_IGMP                       0

#define TCP_MSS                         1460
#ifdef EPASS_BIGSCREEN_LITE
#define TCP_WND                         (32 * TCP_MSS)
#else
#define TCP_WND                         (24 * TCP_MSS)
#endif
#define TCP_SND_BUF                     (6 * TCP_MSS)
#define TCP_SND_QUEUELEN                (4 * TCP_SND_BUF / TCP_MSS)

#define LWIP_NETIF_HOSTNAME             1
#define LWIP_NETIF_STATUS_CALLBACK      1
#define LWIP_NETIF_LINK_CALLBACK        1
#define LWIP_STATS                      0
#define LWIP_CHECKSUM_CTRL_PER_NETIF    0

#define LWIP_DEBUG                      0

#endif /* LWIPOPTS_H */
