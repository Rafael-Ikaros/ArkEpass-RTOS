#include "net_service.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "bsp_ccu.h"
#include "bsp_lradc.h"
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "cli_shell.h"
#include "ff.h"
#include "fido/fido_vault.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/init.h"
#include "lwip/ip.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/etharp.h"
#include "operator_catalog.h"
#include "ota_updater.h"
#include "prts/prts.h"
#include "screenshot_rtos.h"
#include "soft_clock.h"
#include "syscfg.h"
#include "usbd_core.h"
#include "usbd_rndis.h"
#include "vfs_storage.h"

#ifndef EPASS_BIGSCREEN_LITE
extern prts_t g_prts;
#endif

/* LwIP sys_now() millisecond timer */
uint32_t sys_now(void)
{
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}

static struct netif s_netif;
static struct netif s_wifi_netif;
static bool s_lwip_inited = false;
static volatile bool s_net_active = false;
static volatile bool s_wifi_registered = false;
static volatile bool s_wifi_want_link = false;
static bool s_wifi_applied_link = false;
static uint8_t s_dev_mac[6]  = { 0x02, 0xE5, 0x50, 0x00, 0x01, 0x01 };
static uint8_t s_wifi_mac[6] = { 0x02, 0xE5, 0x50, 0xB0, 0x01, 0x01 };
static net_wifi_tx_fn_t s_wifi_tx_fn = NULL;
static void *s_wifi_tx_ctx = NULL;

/* Thread-safe raw Ethernet RX ring from xr819_bh_task -> lwip_net task.
 * 64 slots (~96 KiB) absorbs 1080p H.264 IDR bursts without dropping packets. */
#define NET_WIFI_RX_SLOTS 64U
#define NET_WIFI_RX_MTU   1536U
typedef struct {
    uint16_t len;
    uint8_t  data[NET_WIFI_RX_MTU];
} wifi_rx_slot_t;
static wifi_rx_slot_t s_wifi_rx_ring[NET_WIFI_RX_SLOTS];
static volatile uint32_t s_wifi_rx_head = 0;
static volatile uint32_t s_wifi_rx_tail = 0;
static uint32_t s_wifi_rx_pkts = 0;
static uint32_t s_wifi_tx_pkts = 0;
static uint32_t s_wifi_rx_drop = 0;

static SemaphoreHandle_t s_rx_sem = NULL;
static SemaphoreHandle_t s_tx_sem = NULL;
static TaskHandle_t      s_net_task = NULL;

static uint32_t s_rx_pkts = 0;
static uint32_t s_tx_pkts = 0;
static uint32_t s_tx_err = 0;
static uint32_t s_tx_tmo = 0;
static uint32_t s_dhcp_rx = 0;
static uint32_t s_dhcp_tx = 0;
static uint32_t s_telnet_clients = 0;
static uint32_t s_http_requests = 0;
static volatile uint64_t s_last_http_us = 0ULL;

/* ---------- Alignment-safe embedded DHCPv4 server (ARM926 safe) ---------- */

static struct udp_pcb *s_dhcp_pcb = NULL;
static const uint8_t s_dhcp_server_ip[4] = { 192, 168, 7, 1 };
static const uint8_t s_dhcp_client_ip[4] = { 192, 168, 7, 2 };
static const uint8_t s_dhcp_subnet[4]    = { 255, 255, 255, 0 };
static const uint8_t s_dhcp_magic[4]     = { 0x63, 0x82, 0x53, 0x63 };

static void dhcp_udp_recv_cb(void *arg, struct udp_pcb *upcb, struct pbuf *p,
                             const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    (void)addr;
    if (!p) return;

    /* Strictly isolate embedded DHCP server to RNDIS (rn0); never reply on Wi-Fi (wl0) */
    if (ip_current_input_netif() != &s_netif) {
        pbuf_free(p);
        return;
    }

    uint8_t rx[576];
    uint16_t n = (p->tot_len < sizeof(rx)) ? p->tot_len : (uint16_t)sizeof(rx);
    pbuf_copy_partial(p, rx, n, 0);
    pbuf_free(p);

    if (n < 244U || rx[0] != 1U || memcmp(rx + 236, s_dhcp_magic, 4) != 0) {
        return;
    }

    uint8_t msg_type = 0U;
    uint16_t pos = 240U;
    while (pos < n) {
        uint8_t opt = rx[pos++];
        if (opt == 0U) continue;
        if (opt == 255U) break;
        if (pos >= n) break;
        uint8_t olen = rx[pos++];
        if (pos + olen > n) break;
        if (opt == 53U && olen >= 1U) {
            msg_type = rx[pos];
        }
        pos = (uint16_t)(pos + olen);
    }

    uint8_t reply_type = 0U;
    if (msg_type == 1U) {          /* DHCPDISCOVER -> DHCPOFFER */
        reply_type = 2U;
    } else if (msg_type == 3U) {   /* DHCPREQUEST -> DHCPACK */
        reply_type = 5U;
    } else {
        return;
    }
    s_dhcp_rx++;

    uint8_t tx[300];
    memset(tx, 0, sizeof(tx));
    tx[0] = 2U;               /* BOOTREPLY */
    tx[1] = rx[1];            /* htype */
    tx[2] = rx[2];            /* hlen */
    memcpy(tx + 4, rx + 4, 4);   /* xid */
    tx[10] = 0x80U;           /* broadcast flag so Windows accepts broadcast OFFER/ACK */
    tx[11] = 0x00U;
    memcpy(tx + 16, s_dhcp_client_ip, 4); /* yiaddr = 192.168.7.2 */
    memcpy(tx + 20, s_dhcp_server_ip, 4); /* siaddr = 192.168.7.1 */
    memcpy(tx + 28, rx + 28, 16);         /* chaddr */
    memcpy(tx + 236, s_dhcp_magic, 4);    /* magic cookie */

    uint8_t *o = tx + 240;
    *o++ = 53U; *o++ = 1U; *o++ = reply_type;
    *o++ = 54U; *o++ = 4U; memcpy(o, s_dhcp_server_ip, 4); o += 4;
    *o++ = 51U; *o++ = 4U; *o++ = 0x00; *o++ = 0x01; *o++ = 0x51; *o++ = 0x80;
    *o++ = 1U;  *o++ = 4U; memcpy(o, s_dhcp_subnet, 4); o += 4;
    *o++ = 255U;

    uint16_t tx_len = (uint16_t)(o - tx);
    if (tx_len < 300U) tx_len = 300U;

    struct pbuf *pp = pbuf_alloc(PBUF_TRANSPORT, tx_len, PBUF_POOL);
    if (!pp) return;
    pbuf_take(pp, tx, tx_len);
    if (udp_sendto_if(upcb, pp, IP_ADDR_BROADCAST, port ? port : 68U, &s_netif) == ERR_OK) {
        s_dhcp_tx++;
    }
    pbuf_free(pp);
}

static void dhcp_server_start(void)
{
    if (s_dhcp_pcb) return;
    s_dhcp_pcb = udp_new();
    if (!s_dhcp_pcb) return;
    if (udp_bind(s_dhcp_pcb, IP_ADDR_ANY, 67U) == ERR_OK) {
        udp_bind_netif(s_dhcp_pcb, &s_netif);
        udp_recv(s_dhcp_pcb, dhcp_udp_recv_cb, NULL);
    }
}

/* ---------- LwIP RNDIS netif glue ---------- */

static err_t rndis_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;
    if (!s_net_active) {
        return ERR_IF;
    }
    (void)xSemaphoreTake(s_tx_sem, 0);
    int rc = usbd_rndis_eth_tx(p);
    if (rc != 0) {
        vTaskDelay(pdMS_TO_TICKS(5));
        rc = usbd_rndis_eth_tx(p);
        if (rc != 0) {
            s_tx_err++;
            return ERR_BUF;
        }
    }
    if (xSemaphoreTake(s_tx_sem, pdMS_TO_TICKS(100)) != pdTRUE) {
        s_tx_tmo++;
        return ERR_TIMEOUT;
    }
    s_tx_pkts++;
    return ERR_OK;
}

static err_t rndis_netif_init_cb(struct netif *netif)
{
    netif->hostname = "arkepass";
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP | NETIF_FLAG_UP;
    netif->name[0] = 'r';
    netif->name[1] = 'n';
    netif->output = etharp_output;
    netif->linkoutput = rndis_linkoutput;
    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, s_dev_mac, 6);
    return ERR_OK;
}

static err_t wifi_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;
    if (!s_wifi_applied_link || !s_wifi_tx_fn || !p || p->tot_len == 0U || p->tot_len > NET_WIFI_RX_MTU) {
        return ERR_IF;
    }
    uint8_t frame[NET_WIFI_RX_MTU];
    pbuf_copy_partial(p, frame, p->tot_len, 0);
    if (s_wifi_tx_fn(frame, p->tot_len, s_wifi_tx_ctx) != 0) {
        return ERR_BUF;
    }
    s_wifi_tx_pkts++;
    return ERR_OK;
}

static void wifi_status_cb(struct netif *nif)
{
    if (!nif) return;
    if (netif_is_link_up(nif) && !ip4_addr_isany_val(*netif_ip4_addr(nif))) {
        netif_set_default(nif);
        char ip_s[20], gw_s[20], nm_s[20];
        ip4addr_ntoa_r(netif_ip4_addr(nif), ip_s, sizeof(ip_s));
        ip4addr_ntoa_r(netif_ip4_gw(nif), gw_s, sizeof(gw_s));
        ip4addr_ntoa_r(netif_ip4_netmask(nif), nm_s, sizeof(nm_s));
        printf("[net] wl0 DHCP bound: IP=%s GW=%s MASK=%s (default route)\n", ip_s, gw_s, nm_s);
    }
}

static err_t wifi_netif_init_cb(struct netif *netif)
{
    netif->hostname = "arkepass-wifi";
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
    netif->name[0] = 'w';
    netif->name[1] = 'l';
    netif->output = etharp_output;
    netif->linkoutput = wifi_linkoutput;
    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, s_wifi_mac, 6);
    return ERR_OK;
}

/* ---------- Telnet CLI server (TCP port 23) ---------- */

typedef struct {
    struct tcp_pcb *pcb;
    char            line[256];
    size_t          line_len;
    uint8_t         iac_skip;
} telnet_sess_t;

static void telnet_send_str(struct tcp_pcb *pcb, const char *s, size_t len)
{
    if (!pcb || !s || len == 0U) return;
    /* Convert \n to \r\n for standard Telnet terminals */
    char tmp[512];
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) {
            if (o + 2U >= sizeof(tmp)) {
                (void)tcp_write(pcb, tmp, (u16_t)o, TCP_WRITE_FLAG_COPY);
                o = 0;
            }
            tmp[o++] = '\r';
        }
        if (o + 1U >= sizeof(tmp)) {
            (void)tcp_write(pcb, tmp, (u16_t)o, TCP_WRITE_FLAG_COPY);
            o = 0;
        }
        tmp[o++] = s[i];
    }
    if (o > 0U) {
        (void)tcp_write(pcb, tmp, (u16_t)o, TCP_WRITE_FLAG_COPY);
    }
}

static void telnet_cli_out(const char *s, void *ctx)
{
    if (!s) return;
    telnet_send_str((struct tcp_pcb *)ctx, s, strlen(s));
}

static void telnet_close(telnet_sess_t *ts)
{
    if (!ts) return;
    if (ts->pcb) {
        tcp_arg(ts->pcb, NULL);
        tcp_recv(ts->pcb, NULL);
        tcp_err(ts->pcb, NULL);
        (void)tcp_close(ts->pcb);
        ts->pcb = NULL;
    }
    if (s_telnet_clients > 0U) s_telnet_clients--;
    free(ts);
}

static void telnet_err_cb(void *arg, err_t err)
{
    (void)err;
    telnet_sess_t *ts = (telnet_sess_t *)arg;
    if (ts) {
        ts->pcb = NULL;
        if (s_telnet_clients > 0U) s_telnet_clients--;
        free(ts);
    }
}

static err_t telnet_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    telnet_sess_t *ts = (telnet_sess_t *)arg;
    if (!ts) {
        if (p) pbuf_free(p);
        return ERR_OK;
    }
    if (err != ERR_OK || p == NULL) {
        if (p) pbuf_free(p);
        telnet_close(ts);
        return ERR_OK;
    }

    tcp_recved(tpcb, p->tot_len);

    for (struct pbuf *q = p; q != NULL; q = q->next) {
        const uint8_t *d = (const uint8_t *)q->payload;
        for (u16_t i = 0; i < q->len; i++) {
            uint8_t c = d[i];
            if (ts->iac_skip > 0U) {
                ts->iac_skip--;
                continue;
            }
            if (c == 0xFFU) { /* Telnet IAC command (3 bytes: IAC CMD OPT) */
                ts->iac_skip = 2U;
                continue;
            }
            if (c == '\r' || c == '\n') {
                if (ts->line_len > 0U) {
                    ts->line[ts->line_len] = '\0';
                    if (strcmp(ts->line, "exit") == 0 || strcmp(ts->line, "quit") == 0) {
                        telnet_send_str(tpcb, "Bye.\n", 5);
                        (void)tcp_output(tpcb);
                        pbuf_free(p);
                        telnet_close(ts);
                        return ERR_OK;
                    }
                    cli_shell_process_line(ts->line, telnet_cli_out, tpcb);
                    ts->line_len = 0U;
                    telnet_send_str(tpcb, "epass-rtos> ", 12);
                    (void)tcp_output(tpcb);
                }
            } else if (c == 0x08U || c == 0x7FU) {
                if (ts->line_len > 0U) ts->line_len--;
            } else if (c >= 0x20U && c < 0x7FU && ts->line_len + 1U < sizeof(ts->line)) {
                ts->line[ts->line_len++] = (char)c;
            }
        }
    }

    pbuf_free(p);
    return ERR_OK;
}

static err_t telnet_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !newpcb) return ERR_VAL;

    telnet_sess_t *ts = (telnet_sess_t *)calloc(1, sizeof(*ts));
    if (!ts) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    ts->pcb = newpcb;
    s_telnet_clients++;

    tcp_arg(newpcb, ts);
    tcp_recv(newpcb, telnet_recv_cb);
    tcp_err(newpcb, telnet_err_cb);

    static const char banner[] =
        "ArkEPass FreeRTOS Telnet CLI (type 'help' or 'exit')\n"
        "epass-rtos> ";
    telnet_send_str(newpcb, banner, sizeof(banner) - 1U);
    (void)tcp_output(newpcb);
    return ERR_OK;
}

/* ---------- Minimal HTTP status & CLI API server (TCP port 80) ---------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} str_acc_t;

static void http_cli_out(const char *s, void *ctx)
{
    str_acc_t *a = (str_acc_t *)ctx;
    if (!a || !s || a->len + 1U >= a->cap) return;
    size_t len = strlen(s);
    if (len == 0U) return;
    size_t room = a->cap - 1U - a->len;
    size_t n = (len < room) ? len : room;
    memcpy(a->buf + a->len, s, n);
    a->len += n;
    a->buf[a->len] = '\0';
}

static void url_decode(const char *src, char *dst, size_t dst_sz)
{
    size_t o = 0;
    while (*src && *src != ' ' && *src != '&' && o + 1U < dst_sz) {
        if (*src == '+') {
            dst[o++] = ' ';
            src++;
        } else if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = { src[1], src[2], '\0' };
            dst[o++] = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            dst[o++] = *src++;
        }
    }
    dst[o] = '\0';
}

/* ---------- Incremental LwIP BMP streamer for GET /api/screenshot ---------- */

typedef struct {
    screenshot_scene_t sc;
    uint32_t           w;
    uint32_t           h;
    int32_t            next_y;
    bool               hdr_sent;
} http_bmp_stream_t;

static void http_bmp_close(struct tcp_pcb *tpcb, http_bmp_stream_t *bs)
{
    if (tpcb) {
        tcp_arg(tpcb, NULL);
        tcp_sent(tpcb, NULL);
        tcp_err(tpcb, NULL);
        (void)tcp_close(tpcb);
    }
    free(bs);
}

static void http_bmp_err_cb(void *arg, err_t err)
{
    (void)err;
    free(arg);
}

static void http_bmp_pump(struct tcp_pcb *tpcb, http_bmp_stream_t *bs)
{
    uint32_t row_bytes = (bs->w * 3U + 3U) & ~3U;
    uint8_t row_bgr[800U * 3U + 4U];
    if (row_bytes > sizeof(row_bgr)) {
        http_bmp_close(tpcb, bs);
        return;
    }
    while (bs->next_y >= 0) {
        if (tcp_sndbuf(tpcb) < (u16_t)row_bytes) {
            break;
        }
        memset(row_bgr, 0, row_bytes);
        screenshot_composite_row_bgr(&bs->sc, (uint32_t)bs->next_y, row_bgr, bs->w);
        err_t er = tcp_write(tpcb, row_bgr, (u16_t)row_bytes, TCP_WRITE_FLAG_COPY);
        if (er != ERR_OK) {
            break;
        }
        bs->next_y--;
    }
    (void)tcp_output(tpcb);
    if (bs->next_y < 0) {
        http_bmp_close(tpcb, bs);
    }
}

static err_t http_bmp_sent_cb(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
    (void)len;
    http_bmp_stream_t *bs = (http_bmp_stream_t *)arg;
    if (bs) {
        http_bmp_pump(tpcb, bs);
    }
    return ERR_OK;
}

static bool http_start_screenshot_stream(struct tcp_pcb *tpcb)
{
    http_bmp_stream_t *bs = (http_bmp_stream_t *)calloc(1, sizeof(*bs));
    if (!bs) return false;

    /* Snapshot live DEBE layers via screenshot_rtos helper */
    extern void screenshot_snapshot_live_scene_public(screenshot_scene_t *sc);
    screenshot_snapshot_live_scene_public(&bs->sc);
    uint32_t sw = SCREENSHOT_W, sh = SCREENSHOT_H;
    bsp_disp_get_safe_size(&sw, &sh);
    if (sw > 800U) sw = 800U;
    bs->w = sw;
    bs->h = sh;
    bs->next_y = (int32_t)sh - 1;

    uint32_t row_bytes = (sw * 3U + 3U) & ~3U;
    uint32_t total_sz = 54U + row_bytes * sh;

    char http_hdr[192];
    uint8_t bmp_hdr[54];
    screenshot_build_bmp_header(bmp_hdr, sw, sh);
    int hlen = snprintf(http_hdr, sizeof(http_hdr),
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: image/bmp\r\n"
                        "Content-Length: %u\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        (unsigned)total_sz);

    tcp_arg(tpcb, bs);
    tcp_sent(tpcb, http_bmp_sent_cb);
    tcp_err(tpcb, http_bmp_err_cb);
    (void)tcp_write(tpcb, http_hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
    (void)tcp_write(tpcb, bmp_hdr, (u16_t)sizeof(bmp_hdr), TCP_WRITE_FLAG_COPY);
    http_bmp_pump(tpcb, bs);
    return true;
}

/* ---------- Streaming HTTP OTA Upload (POST /api/ota/upload) & Async Flash Job ---------- */

#define HTTP_OTA_MAX_BYTES      (12U * 1024U * 1024U)
#define HTTP_OTA_PART_PATH      "1:/update/epass-universal.epu.part"
#define HTTP_OTA_FINAL_PATH     "1:/update/epass-universal.epu"

typedef struct {
    volatile bool running;
    volatile bool done;
    volatile bool ok;
    volatile int  pct;
    volatile int  rc;
    char          stage[64];
    char          error[128];
    char          path[96];
} http_ota_job_t;

static http_ota_job_t s_ota_job;
static volatile bool  s_ota_upload_active = false;

static void json_copy_safe(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0U) return;
    size_t j = 0U;
    if (src) {
        for (size_t i = 0U; src[i] != '\0' && j + 1U < dst_sz; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c == '"' || c == '\\') {
                dst[j++] = '\'';
            } else if (c < 0x20U) {
                dst[j++] = ' ';
            } else {
                dst[j++] = (char)c;
            }
        }
    }
    dst[j] = '\0';
}

static void http_ota_progress_cb(int percent, const char *stage, void *ctx)
{
    (void)ctx;
    s_ota_job.pct = percent;
    if (stage) {
        json_copy_safe(s_ota_job.stage, sizeof(s_ota_job.stage), stage);
    }
}

static void http_ota_flash_task(void *arg)
{
    (void)arg;
    char err[128] = "";
    int rc = ota_flash_file(s_ota_job.path, http_ota_progress_cb, NULL, err, sizeof(err));
    s_ota_job.rc = rc;
    if (rc == OTA_OK) {
        (void)f_unlink(s_ota_job.path);
        (void)vfs_storage_sync_nand();
        s_ota_job.pct = 100;
        s_ota_job.ok = true;
        json_copy_safe(s_ota_job.stage, sizeof(s_ota_job.stage), "OTA 校验通过");
        s_ota_job.error[0] = '\0';
    } else {
        s_ota_job.ok = false;
        json_copy_safe(s_ota_job.error, sizeof(s_ota_job.error),
                       err[0] ? err : "OTA flash failed");
        json_copy_safe(s_ota_job.stage, sizeof(s_ota_job.stage), "OTA 写入失败");
    }
    s_ota_job.done = true;
    s_ota_job.running = false;
    vTaskDelete(NULL);
}

typedef struct {
    char     hdr_buf[1024];
    size_t   hdr_len;
    bool     hdr_done;
    uint32_t content_len;
    uint32_t received;
    FIL      fil;
    bool     file_open;
    bool     failed;
    char     err_msg[96];
    uint8_t  wr_buf[4096];
    size_t   wr_used;
} http_ota_upload_t;

static void http_ota_upload_cleanup(http_ota_upload_t *up, bool unlink_part)
{
    if (!up) return;
    if (up->file_open) {
        (void)f_close(&up->fil);
        up->file_open = false;
    }
    if (unlink_part) {
        (void)f_unlink(HTTP_OTA_PART_PATH);
    }
    s_ota_upload_active = false;
    free(up);
}

static bool http_ota_flush_buf(http_ota_upload_t *up)
{
    if (up->wr_used == 0U) return true;
    UINT bw = 0U;
    FRESULT fr = f_write(&up->fil, up->wr_buf, (UINT)up->wr_used, &bw);
    if (fr != FR_OK || bw != (UINT)up->wr_used) {
        up->failed = true;
        snprintf(up->err_msg, sizeof(up->err_msg), "SPI-NAND write failed (fr=%d)", (int)fr);
        return false;
    }
    up->wr_used = 0U;
    return true;
}

static void http_ota_feed_body(http_ota_upload_t *up, const uint8_t *data, size_t len)
{
    if (up->failed || len == 0U || up->received >= up->content_len) return;
    uint32_t rem = up->content_len - up->received;
    if (len > rem) len = rem;

    size_t off = 0U;
    while (off < len && !up->failed) {
        size_t space = sizeof(up->wr_buf) - up->wr_used;
        size_t chunk = (len - off < space) ? (len - off) : space;
        memcpy(up->wr_buf + up->wr_used, data + off, chunk);
        up->wr_used += chunk;
        up->received += (uint32_t)chunk;
        off += chunk;
        if (up->wr_used == sizeof(up->wr_buf)) {
            (void)http_ota_flush_buf(up);
        }
    }
}

static bool http_parse_content_length(const char *hdr, uint32_t *out_len)
{
    const char *p = hdr;
    while (*p) {
        const char *eol = strstr(p, "\r\n");
        size_t l = eol ? (size_t)(eol - p) : strlen(p);
        if (l > 15U && strncasecmp(p, "Content-Length:", 15) == 0) {
            const char *v = p + 15;
            while (*v == ' ' || *v == '\t') v++;
            unsigned long cl = strtoul(v, NULL, 10);
            *out_len = (uint32_t)cl;
            return true;
        }
        if (!eol) break;
        p = eol + 2;
    }
    return false;
}

static void http_ota_upload_finish(struct tcp_pcb *tpcb, http_ota_upload_t *up)
{
    char body[256];
    int status_code = 200;
    const char *status_txt = "OK";

    if (!up->failed) {
        if (!http_ota_flush_buf(up)) {
            status_code = 500;
            status_txt = "Internal Server Error";
        } else {
            (void)f_sync(&up->fil);
            (void)f_close(&up->fil);
            up->file_open = false;
            (void)f_unlink(HTTP_OTA_FINAL_PATH);
            FRESULT rfr = f_rename(HTTP_OTA_PART_PATH, HTTP_OTA_FINAL_PATH);
            if (rfr != FR_OK) {
                up->failed = true;
                snprintf(up->err_msg, sizeof(up->err_msg), "rename failed (fr=%d)", (int)rfr);
                status_code = 500;
                status_txt = "Internal Server Error";
            } else {
                (void)vfs_storage_sync_nand();
            }
        }
    } else {
        status_code = 400;
        status_txt = "Bad Request";
    }

    if (!up->failed) {
        snprintf(body, sizeof(body),
                 "{\"ok\":true,\"bytes\":%lu,\"path\":\"%s\"}\n",
                 (unsigned long)up->received, HTTP_OTA_FINAL_PATH);
    } else {
        char safe_err[96];
        json_copy_safe(safe_err, sizeof(safe_err), up->err_msg[0] ? up->err_msg : "upload failed");
        snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}\n", safe_err);
    }

    char hdr[192];
    size_t blen = strlen(body);
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: application/json; charset=utf-8\r\n"
                        "Content-Length: %u\r\n"
                        "Connection: close\r\n\r\n",
                        status_code, status_txt, (unsigned)blen);

    tcp_arg(tpcb, NULL);
    tcp_recv(tpcb, NULL);
    tcp_err(tpcb, NULL);
    (void)tcp_write(tpcb, hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
    (void)tcp_write(tpcb, body, (u16_t)blen, TCP_WRITE_FLAG_COPY);
    (void)tcp_output(tpcb);
    (void)tcp_close(tpcb);
    http_ota_upload_cleanup(up, up->failed);
}

static void http_ota_upload_err_cb(void *arg, err_t err)
{
    (void)err;
    http_ota_upload_cleanup((http_ota_upload_t *)arg, true);
}

static err_t http_ota_upload_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    http_ota_upload_t *up = (http_ota_upload_t *)arg;
    if (!up) {
        if (p) {
            tcp_recved(tpcb, p->tot_len);
            pbuf_free(p);
        }
        (void)tcp_close(tpcb);
        return ERR_OK;
    }
    if (err != ERR_OK || p == NULL) {
        if (p) pbuf_free(p);
        tcp_arg(tpcb, NULL);
        tcp_recv(tpcb, NULL);
        tcp_err(tpcb, NULL);
        (void)tcp_close(tpcb);
        http_ota_upload_cleanup(up, true);
        return ERR_OK;
    }

    s_last_http_us = bsp_timer_get_us64();
    for (struct pbuf *q = p; q != NULL && !up->failed; q = q->next) {
        const uint8_t *ptr = (const uint8_t *)q->payload;
        size_t len = q->len;
        if (!up->hdr_done) {
            size_t avail = sizeof(up->hdr_buf) - 1U - up->hdr_len;
            size_t take = (len < avail) ? len : avail;
            memcpy(up->hdr_buf + up->hdr_len, ptr, take);
            up->hdr_len += take;
            up->hdr_buf[up->hdr_len] = '\0';

            char *sep = strstr(up->hdr_buf, "\r\n\r\n");
            if (!sep) {
                if (up->hdr_len >= sizeof(up->hdr_buf) - 1U) {
                    up->failed = true;
                    snprintf(up->err_msg, sizeof(up->err_msg), "HTTP header too large");
                }
                continue;
            }
            size_t hdr_bytes = (size_t)(sep - up->hdr_buf) + 4U;
            size_t extra_in_buf = up->hdr_len - hdr_bytes;
            uint32_t cl = 0U;
            if (!http_parse_content_length(up->hdr_buf, &cl) || cl < 64U || cl > HTTP_OTA_MAX_BYTES) {
                up->failed = true;
                snprintf(up->err_msg, sizeof(up->err_msg), "invalid Content-Length (%lu)", (unsigned long)cl);
                break;
            }
            if (s_ota_job.running) {
                up->failed = true;
                snprintf(up->err_msg, sizeof(up->err_msg), "OTA flash already in progress");
                break;
            }
            (void)f_mkdir("1:/update");
            FRESULT fr = f_open(&up->fil, HTTP_OTA_PART_PATH, FA_CREATE_ALWAYS | FA_WRITE);
            if (fr != FR_OK) {
                up->failed = true;
                snprintf(up->err_msg, sizeof(up->err_msg), "cannot open NAND update file (fr=%d)", (int)fr);
                break;
            }
            up->content_len = cl;
            up->file_open = true;
            up->hdr_done = true;

            if (extra_in_buf > 0U) {
                http_ota_feed_body(up, (const uint8_t *)(up->hdr_buf + hdr_bytes), extra_in_buf);
            }
            if (len > take) {
                http_ota_feed_body(up, ptr + take, len - take);
            }
        } else {
            http_ota_feed_body(up, ptr, len);
        }
    }

    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);

    if (up->failed || (up->hdr_done && up->received >= up->content_len)) {
        http_ota_upload_finish(tpcb, up);
    }
    return ERR_OK;
}

static bool http_start_ota_upload(struct tcp_pcb *tpcb, struct pbuf *p)
{
    if (s_ota_upload_active || s_ota_job.running) {
        return false;
    }
    http_ota_upload_t *up = (http_ota_upload_t *)calloc(1, sizeof(*up));
    if (!up) return false;
    s_ota_upload_active = true;
    tcp_arg(tpcb, up);
    tcp_recv(tpcb, http_ota_upload_recv_cb);
    tcp_err(tpcb, http_ota_upload_err_cb);
    (void)http_ota_upload_recv_cb(up, tpcb, p, ERR_OK);
    return true;
}

static const char s_webui_html[] =
    "<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>ArkEPass FreeRTOS</title><style>"
    "body{font-family:sans-serif;background:#101419;color:#e6edf3;margin:16px;max-width:720px}"
    "h2{color:#1793d1;margin:0 0 12px}button{background:#1793d1;color:#fff;border:0;padding:6px 12px;border-radius:4px;cursor:pointer;margin:2px}"
    "button.del{background:#c0392b}.card{background:#192028;padding:12px;border-radius:8px;margin-bottom:12px}"
    "img{border:1px solid #2b3643;max-width:240px;display:block;margin-top:8px}"
    "table{width:100%;border-collapse:collapse}td{padding:6px;border-bottom:1px solid #26303c}"
    "</style></head><body><h2>ArkEPass FreeRTOS Web Manager</h2>"
    "<div class=card id=st>Loading...</div>"
    "<div class=card><b>Virtual Remote (B0.1)</b><br>"
    "<button onclick=\"rc('ui key 1')\">KEY1 Up</button>"
    "<button onclick=\"rc('ui key 2')\">KEY2 Down</button>"
    "<button onclick=\"rc('ui key 3')\">KEY3 OK</button>"
    "<button onclick=\"rc('ui key 4')\">KEY4 Back</button>"
    "<button onclick=\"rc('ui scr main')\">Menu</button>"
    "<button onclick=\"rc('app switch bambu_panel')\">Bambu Panel</button>"
    "<button onclick=\"rc('app switch usb_cast')\">USB Cast</button>"
    "<button class=del onclick=\"rc('app stop')\">Stop App</button></div>"
    "<div class=card><b>Boot Auto-Launch</b><br>"
    "<button onclick=\"setBootApp('bambu_panel')\">Boot: Bambu Panel</button>"
    "<button onclick=\"setBootApp('usb_cast')\">Boot: USB Cast</button>"
    "<button onclick=\"setBootApp('none')\">Boot: Main Menu</button></div>"
    "<div class=card><b>Controls</b><br>"
    "<button onclick='syncTime()'>Sync PC Time</button>"
    "<button onclick='setBoot(0)'>Splash: Clean Logo</button>"
    "<button onclick='setBoot(1)'>Splash: srgnboot BIOS</button>"
    "<button onclick='reloadShot()'>Refresh Screen</button>"
    "<img id=shot src='/api/screenshot'></div>"
    "<div class=card><b>Operators</b><table id=ops></table></div>"
    "<script>"
    "async function rc(c){await fetch('/api/cmd?c='+encodeURIComponent(c));setTimeout(reloadShot,450);}"
    "async function load(){let s=await(await fetch('/api/status')).json();"
    "st.textContent=`CPU ${s.cpu_mhz}MHz | Bat ${s.bat_mv}mV (${s.bat_pct}%) | Time ${s.time} | BootApp ${s.boot_app||'none'} | BootStyle ${s.boot_style}`;"
    "let o=await(await fetch('/api/operators')).json();ops.innerHTML='';"
    "o.operators.forEach(x=>{let tr=document.createElement('tr');"
    "tr.innerHTML=`<td>${x.idx==o.current?'<b>* ':''}${x.name}${x.idx==o.current?'</b>':''} <small>(${x.source})</small></td>"
    "<td><button onclick='sel(${x.idx})'>Play</button>"
    "${x.source!='builtin'?`<button class=del onclick='delOp(${x.idx})'>Del</button>`:''}</td>`;ops.appendChild(tr);});}"
    "async function sel(i){await fetch('/api/operators/select?idx='+i);load();}"
    "async function delOp(i){if(confirm('Delete operator?')){await fetch('/api/operators/delete?idx='+i);load();}}"
    "async function syncTime(){let e=Math.floor(Date.now()/1000),tz=-Math.round(new Date().getTimezoneOffset()/60);"
    "await fetch(`/api/time?epoch=${e}&tz=${tz}`);load();}"
    "async function setBoot(b){await fetch('/api/boot_style?style='+b);load();}"
    "async function setBootApp(a){await fetch('/api/boot_app?app='+encodeURIComponent(a));load();}"
    "function reloadShot(){shot.src='/api/screenshot?t='+Date.now();}"
    "load();</script></body></html>";

static err_t http_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (err != ERR_OK || p == NULL) {
        if (p) pbuf_free(p);
        (void)tcp_close(tpcb);
        return ERR_OK;
    }

    char req[256];
    u16_t n = p->tot_len < (sizeof(req) - 1U) ? p->tot_len : (u16_t)(sizeof(req) - 1U);
    pbuf_copy_partial(p, req, n, 0);
    req[n] = '\0';

    s_http_requests++;
    s_last_http_us = bsp_timer_get_us64();

    if (fido_security_lock_is_active()) {
        tcp_recved(tpcb, p->tot_len);
        pbuf_free(p);
        const char *deny_body = "{\"ok\":false,\"error\":\"blocked in hardware security mode\"}\n";
        char hdr[176];
        int hlen = snprintf(hdr, sizeof(hdr),
                            "HTTP/1.1 403 Forbidden\r\n"
                            "Content-Type: application/json; charset=utf-8\r\n"
                            "Content-Length: %u\r\n"
                            "Connection: close\r\n\r\n",
                            (unsigned)strlen(deny_body));
        (void)tcp_write(tpcb, hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
        (void)tcp_write(tpcb, deny_body, (u16_t)strlen(deny_body), TCP_WRITE_FLAG_COPY);
        (void)tcp_output(tpcb);
        (void)tcp_close(tpcb);
        return ERR_OK;
    }

    if (strncmp(req, "POST /api/ota/upload", 20) == 0) {
        if (http_start_ota_upload(tpcb, p)) {
            return ERR_OK;
        }
        tcp_recved(tpcb, p->tot_len);
        pbuf_free(p);
        const char *busy_body = "{\"ok\":false,\"error\":\"OTA busy or OOM\"}\n";
        char hdr[160];
        int hlen = snprintf(hdr, sizeof(hdr),
                            "HTTP/1.1 409 Conflict\r\n"
                            "Content-Type: application/json; charset=utf-8\r\n"
                            "Content-Length: %u\r\n"
                            "Connection: close\r\n\r\n",
                            (unsigned)strlen(busy_body));
        (void)tcp_write(tpcb, hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
        (void)tcp_write(tpcb, busy_body, (u16_t)strlen(busy_body), TCP_WRITE_FLAG_COPY);
        (void)tcp_output(tpcb);
        (void)tcp_close(tpcb);
        return ERR_OK;
    }

    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);

    if (strncmp(req, "GET /api/screenshot", 19) == 0) {
        if (http_start_screenshot_stream(tpcb)) {
            return ERR_OK;
        }
    }

    if (strncmp(req, "GET / ", 6) == 0 || strncmp(req, "GET /index.html", 15) == 0) {
        char hdr[192];
        size_t blen = sizeof(s_webui_html) - 1U;
        int hlen = snprintf(hdr, sizeof(hdr),
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: text/html; charset=utf-8\r\n"
                            "Content-Length: %u\r\n"
                            "Connection: close\r\n\r\n",
                            (unsigned)blen);
        (void)tcp_write(tpcb, hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
        (void)tcp_write(tpcb, s_webui_html, (u16_t)blen, TCP_WRITE_FLAG_COPY);
        (void)tcp_output(tpcb);
        (void)tcp_close(tpcb);
        return ERR_OK;
    }

    char *body = (char *)malloc(3072);
    if (!body) {
        (void)tcp_close(tpcb);
        return ERR_OK;
    }
    body[0] = '\0';
    const char *ctype = "application/json; charset=utf-8";

    if (strncmp(req, "GET /api/cmd?c=", 15) == 0) {
        ctype = "text/plain; charset=utf-8";
        char cmd[128];
        url_decode(req + 15, cmd, sizeof(cmd));
        str_acc_t acc = { body, 3072, 0 };
        cli_shell_process_line(cmd, http_cli_out, &acc);
    } else if (strncmp(req, "POST /api/ota/flash", 19) == 0 ||
               strncmp(req, "GET /api/ota/flash", 18) == 0) {
        if (s_ota_job.running || s_ota_upload_active) {
            snprintf(body, 3072, "{\"ok\":false,\"error\":\"OTA task already running\"}\n");
        } else {
            memset(&s_ota_job, 0, sizeof(s_ota_job));
            s_ota_job.running = true;
            s_ota_job.pct = 1;
            snprintf(s_ota_job.path, sizeof(s_ota_job.path), "%s", HTTP_OTA_FINAL_PATH);
            json_copy_safe(s_ota_job.stage, sizeof(s_ota_job.stage), "准备校验更新包...");
            if (xTaskCreate(http_ota_flash_task, "http_ota", 4096, NULL, 3, NULL) == pdPASS) {
                snprintf(body, 3072, "{\"ok\":true,\"started\":true}\n");
            } else {
                s_ota_job.running = false;
                snprintf(body, 3072, "{\"ok\":false,\"error\":\"failed to spawn OTA task\"}\n");
            }
        }
    } else if (strncmp(req, "GET /api/ota/progress", 21) == 0) {
        snprintf(body, 3072,
                 "{\"running\":%s,\"done\":%s,\"ok\":%s,\"pct\":%d,\"rc\":%d,\"stage\":\"%s\",\"error\":\"%s\"}\n",
                 s_ota_job.running ? "true" : "false",
                 s_ota_job.done ? "true" : "false",
                 s_ota_job.ok ? "true" : "false",
                 s_ota_job.pct,
                 s_ota_job.rc,
                 s_ota_job.stage,
                 s_ota_job.error);
    } else if (strncmp(req, "GET /api/operators/select?idx=", 30) == 0) {
#ifdef EPASS_BIGSCREEN_LITE
        snprintf(body, 3072, "{\"ok\":false,\"error\":\"lite mode\"}\n");
#else
        int idx = atoi(req + 30);
        if (idx >= 0 && idx < g_prts.operator_count) {
            prts_request_set_operator(&g_prts, idx);
            snprintf(body, 3072, "{\"ok\":true,\"selected\":%d}\n", idx);
        } else {
            snprintf(body, 3072, "{\"ok\":false,\"error\":\"bad idx\"}\n");
        }
#endif
    } else if (strncmp(req, "GET /api/operators/delete?idx=", 30) == 0) {
#ifdef EPASS_BIGSCREEN_LITE
        snprintf(body, 3072, "{\"ok\":false,\"error\":\"lite mode\"}\n");
#else
        int idx = atoi(req + 30);
        int rc = operator_catalog_delete_index(idx);
        snprintf(body, 3072, "{\"ok\":%s,\"rc\":%d}\n", rc == 0 ? "true" : "false", rc);
#endif
    } else if (strncmp(req, "GET /api/operators", 18) == 0) {
#ifdef EPASS_BIGSCREEN_LITE
        snprintf(body, 3072, "{\"current\":0,\"count\":0,\"operators\":[]}\n");
#else
        (void)operator_catalog_build_json(body, 3072);
#endif
    } else if (strncmp(req, "GET /api/boot_app", 17) == 0) {
        syscfg_data_t *cfg = vfs_get_syscfg();
        const char *ap = strstr(req, "app=");
        if (ap) {
            char val[32];
            url_decode(ap + 4, val, sizeof(val));
            uint8_t ba = EPASS_BOOT_APP_NONE;
            if (cfg && syscfg_parse_boot_app(val, &ba)) {
                cfg->boot_app = ba;
                int rc = vfs_save_syscfg();
                snprintf(body, 3072, "{\"ok\":true,\"boot_app\":\"%s\",\"rc\":%d}\n",
                         syscfg_boot_app_name(cfg->boot_app), rc);
            } else {
                snprintf(body, 3072, "{\"ok\":false,\"error\":\"bad boot_app\"}\n");
            }
        } else {
            snprintf(body, 3072, "{\"ok\":true,\"boot_app\":\"%s\"}\n",
                     syscfg_boot_app_name(cfg ? cfg->boot_app : EPASS_BOOT_APP_NONE));
        }
    } else if (strncmp(req, "GET /api/time?epoch=", 20) == 0 ||
               strncmp(req, "POST /api/time?epoch=", 21) == 0) {
        const char *ep = strstr(req, "epoch=");
        const char *tzp = strstr(req, "tz=");
        uint64_t epoch = ep ? strtoull(ep + 6, NULL, 10) : 0ULL;
        int8_t tz = tzp ? (int8_t)atoi(tzp + 3) : soft_clock_get_tz();
        if (epoch > 0ULL) {
            soft_clock_set(epoch, tz);
            syscfg_data_t *cfg = vfs_get_syscfg();
            if (cfg && cfg->tz_offset_hours != tz) {
                cfg->tz_offset_hours = tz;
                (void)vfs_save_syscfg();
            }
        }
        char tbuf[40];
        soft_clock_format_iso(tbuf, sizeof(tbuf));
        snprintf(body, 3072, "{\"ok\":true,\"time\":\"%s\"}\n", tbuf);
    } else if (strncmp(req, "GET /api/boot_style?style=", 26) == 0) {
        int st = atoi(req + 26);
        syscfg_data_t *cfg = vfs_get_syscfg();
        if (cfg && (st == 0 || st == 1)) {
            cfg->boot_style = (uint8_t)st;
            (void)vfs_save_syscfg();
        }
        snprintf(body, 3072, "{\"ok\":true,\"boot_style\":%d}\n", cfg ? (int)cfg->boot_style : 0);
    } else {
        bsp_battery_info_t bi;
        bsp_battery_read(&bi);
        char tbuf[40];
        soft_clock_format_iso(tbuf, sizeof(tbuf));
        syscfg_data_t *cfg = vfs_get_syscfg();
        snprintf(body, 3072,
                 "{\"device\":\"ArkEPass FreeRTOS\",\"ip\":\"192.168.7.1\","
                 "\"cpu_mhz\":%lu,\"uptime_ms\":%llu,"
                 "\"bat_mv\":%lu,\"bat_pct\":%d,\"charging\":%s,"
                 "\"boot_style\":%u,\"boot_app\":\"%s\",\"lite\":%s,\"time\":\"%s\","
                 "\"op_idx\":%d,\"op_count\":%d,\"rx\":%lu,\"tx\":%lu}\n",
                 (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL),
                 (unsigned long long)(bsp_timer_get_us64() / 1000ULL),
                 (unsigned long)bi.voltage_mv, bi.percent,
                 bi.charging ? "true" : "false",
                 cfg ? (unsigned)cfg->boot_style : 0U,
                 syscfg_boot_app_name(cfg ? cfg->boot_app : EPASS_BOOT_APP_NONE),
#ifdef EPASS_BIGSCREEN_LITE
                 "true",
                 tbuf,
                 0, 0,
#else
                 "false",
                 tbuf,
                 g_prts.operator_index, g_prts.operator_count,
#endif
                 (unsigned long)s_rx_pkts, (unsigned long)s_tx_pkts);
    }

    char hdr[192];
    size_t blen = strlen(body);
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %u\r\n"
                        "Connection: close\r\n\r\n",
                        ctype, (unsigned)blen);
    (void)tcp_write(tpcb, hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
    (void)tcp_write(tpcb, body, (u16_t)blen, TCP_WRITE_FLAG_COPY);
    (void)tcp_output(tpcb);
    (void)tcp_close(tpcb);
    free(body);
    return ERR_OK;
}

static err_t http_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !newpcb) return ERR_VAL;
    tcp_recv(newpcb, http_recv_cb);
    return ERR_OK;
}

/* ---------- UDP :9001 PC Performance Monitor receiver ---------- */

static struct udp_pcb  *s_pcmon_pcb = NULL;
static net_udp_rx_cb_t  s_pcmon_cb  = NULL;
static void            *s_pcmon_ctx = NULL;

static void pcmon_udp_recv_cb(void *arg, struct udp_pcb *upcb, struct pbuf *p,
                              const ip_addr_t *addr, u16_t port)
{
    (void)arg;
    (void)upcb;
    if (!p) return;
    net_udp_rx_cb_t cb = s_pcmon_cb;
    void *ctx = s_pcmon_ctx;
    if (cb) {
        uint8_t buf[512];
        uint16_t n = (p->tot_len <= sizeof(buf)) ? p->tot_len : (uint16_t)sizeof(buf);
        pbuf_copy_partial(p, buf, n, 0);
        uint32_t ip_be = addr ? ip4_addr_get_u32(ip_2_ip4(addr)) : 0U;
        cb(buf, n, ip_be, port, ctx);
    }
    pbuf_free(p);
}

void net_service_set_pcmon_cb(net_udp_rx_cb_t cb, void *ctx)
{
    taskENTER_CRITICAL();
    s_pcmon_cb = cb;
    s_pcmon_ctx = ctx;
    taskEXIT_CRITICAL();
}

/* ---------- TCP :9000 USB Screen Cast streaming server ---------- */

#define CAST_RING_SIZE  (256U * 1024U)
#define CAST_CTRL_CAP   128U

typedef struct {
    bool              active;
    bool              close_req;
    struct tcp_pcb   *listen_pcb;
    struct tcp_pcb   *client_pcb;
    uint8_t          *ring;
    uint32_t          head;
    uint32_t          tail;
    uint32_t          pending_recved;
    bool              eof;
    SemaphoreHandle_t rx_sem;

    uint8_t           ctrl_buf[CAST_CTRL_CAP];
    uint16_t          ctrl_len;
} cast_srv_t;

static cast_srv_t s_cast;

static uint32_t cast_ring_used_locked(void)
{
    return (s_cast.head - s_cast.tail);
}

static uint32_t cast_ring_free_locked(void)
{
    return CAST_RING_SIZE - (s_cast.head - s_cast.tail);
}

static void cast_close_client_in_net_task(void)
{
    if (s_cast.client_pcb) {
        tcp_arg(s_cast.client_pcb, NULL);
        tcp_recv(s_cast.client_pcb, NULL);
        tcp_err(s_cast.client_pcb, NULL);
        (void)tcp_close(s_cast.client_pcb);
        s_cast.client_pcb = NULL;
    }
    taskENTER_CRITICAL();
    s_cast.eof = true;
    s_cast.pending_recved = 0U;
    s_cast.ctrl_len = 0U;
    taskEXIT_CRITICAL();
    if (s_cast.rx_sem) xSemaphoreGive(s_cast.rx_sem);
}

static void cast_err_cb(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    s_cast.client_pcb = NULL;
    taskENTER_CRITICAL();
    s_cast.eof = true;
    s_cast.pending_recved = 0U;
    taskEXIT_CRITICAL();
    if (s_cast.rx_sem) xSemaphoreGive(s_cast.rx_sem);
}

static err_t cast_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (err != ERR_OK || tpcb != s_cast.client_pcb) {
        if (p) pbuf_free(p);
        return ERR_OK;
    }
    if (!p) {
        cast_close_client_in_net_task();
        return ERR_OK;
    }
    if (!s_cast.active || !s_cast.ring) {
        tcp_recved(tpcb, p->tot_len);
        pbuf_free(p);
        cast_close_client_in_net_task();
        return ERR_OK;
    }

    uint32_t len = p->tot_len;
    uint32_t free_sz;
    taskENTER_CRITICAL();
    free_sz = cast_ring_free_locked();
    taskEXIT_CRITICAL();

    if (len > free_sz) {
        /* Backpressure: keep pbuf in LwIP until consumer drains ring */
        return ERR_MEM;
    }

    uint32_t h = s_cast.head & (CAST_RING_SIZE - 1U);
    uint32_t first = CAST_RING_SIZE - h;
    if (first >= len) {
        pbuf_copy_partial(p, s_cast.ring + h, (u16_t)len, 0);
    } else {
        pbuf_copy_partial(p, s_cast.ring + h, (u16_t)first, 0);
        pbuf_copy_partial(p, s_cast.ring, (u16_t)(len - first), (u16_t)first);
    }

    taskENTER_CRITICAL();
    s_cast.head += len;
    taskEXIT_CRITICAL();

    /* Credit TCP window immediately only when ring still has >= 64 KiB headroom */
    if (free_sz - len >= (64U * 1024U)) {
        tcp_recved(tpcb, (u16_t)len);
    } else {
        taskENTER_CRITICAL();
        s_cast.pending_recved += len;
        taskEXIT_CRITICAL();
    }
    pbuf_free(p);
    if (s_cast.rx_sem) xSemaphoreGive(s_cast.rx_sem);
    return ERR_OK;
}

static err_t cast_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !newpcb) return ERR_VAL;
    if (!s_cast.active || !s_cast.ring) {
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    if (s_cast.client_pcb) {
        cast_close_client_in_net_task();
    }
    taskENTER_CRITICAL();
    s_cast.head = 0U;
    s_cast.tail = 0U;
    s_cast.eof = false;
    s_cast.pending_recved = 0U;
    s_cast.ctrl_len = 0U;
    taskEXIT_CRITICAL();

    s_cast.client_pcb = newpcb;
    tcp_nagle_disable(newpcb);
    tcp_arg(newpcb, &s_cast);
    tcp_recv(newpcb, cast_recv_cb);
    tcp_err(newpcb, cast_err_cb);
    if (s_cast.rx_sem) xSemaphoreGive(s_cast.rx_sem);
    printf("[cast] TCP client connected on :%u\n", (unsigned)NET_CAST_TCP_PORT);
    return ERR_OK;
}

int net_cast_start(void)
{
    if (!s_cast.rx_sem) {
        s_cast.rx_sem = xSemaphoreCreateBinary();
    }
    if (!s_cast.ring) {
        s_cast.ring = (uint8_t *)malloc(CAST_RING_SIZE);
        if (!s_cast.ring) {
            return -1;
        }
    }
    taskENTER_CRITICAL();
    s_cast.head = 0U;
    s_cast.tail = 0U;
    s_cast.pending_recved = 0U;
    s_cast.ctrl_len = 0U;
    s_cast.eof = false;
    s_cast.close_req = false;
    s_cast.active = true;
    taskEXIT_CRITICAL();
    if (s_rx_sem) xSemaphoreGive(s_rx_sem);
    return 0;
}

void net_cast_stop(void)
{
    taskENTER_CRITICAL();
    s_cast.active = false;
    s_cast.close_req = true;
    taskEXIT_CRITICAL();
    if (s_rx_sem) xSemaphoreGive(s_rx_sem);
    /* Wait briefly for lwip_net to close PCB before freeing ring */
    for (int i = 0; i < 40 && s_cast.client_pcb != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (s_cast.ring) {
        free(s_cast.ring);
        s_cast.ring = NULL;
    }
}

bool net_cast_is_connected(void)
{
    return s_cast.active && (s_cast.client_pcb != NULL) && !s_cast.eof;
}

int net_cast_recv(uint8_t *dst, size_t max_len, uint32_t timeout_ms)
{
    if (!dst || max_len == 0U || !s_cast.active || !s_cast.ring) {
        return -1;
    }
    uint64_t deadline = bsp_timer_get_us64() + (uint64_t)timeout_ms * 1000ULL;
    for (;;) {
        uint32_t avail;
        bool eof;
        taskENTER_CRITICAL();
        avail = cast_ring_used_locked();
        eof = s_cast.eof;
        taskEXIT_CRITICAL();

        if (avail > 0U) {
            uint32_t take = (avail < (uint32_t)max_len) ? avail : (uint32_t)max_len;
            uint32_t t = s_cast.tail & (CAST_RING_SIZE - 1U);
            uint32_t first = CAST_RING_SIZE - t;
            if (first >= take) {
                memcpy(dst, s_cast.ring + t, take);
            } else {
                memcpy(dst, s_cast.ring + t, first);
                memcpy(dst + first, s_cast.ring, take - first);
            }
            bool need_wake = false;
            taskENTER_CRITICAL();
            s_cast.tail += take;
            if (s_cast.pending_recved > 0U) {
                need_wake = true;
            }
            taskEXIT_CRITICAL();
            if (need_wake && s_rx_sem) {
                xSemaphoreGive(s_rx_sem);
            }
            return (int)take;
        }

        if (eof || !s_cast.active) {
            return -1;
        }
        uint64_t now = bsp_timer_get_us64();
        if (now >= deadline) {
            return 0;
        }
        uint32_t rem_ms = (uint32_t)((deadline - now) / 1000ULL);
        if (rem_ms == 0U) rem_ms = 1U;
        if (rem_ms > 20U) rem_ms = 20U;
        (void)xSemaphoreTake(s_cast.rx_sem, pdMS_TO_TICKS(rem_ms));
    }
}

int net_cast_send_ctrl(const uint8_t *data, size_t len)
{
    if (!data || len == 0U || len > CAST_CTRL_CAP || !net_cast_is_connected()) {
        return -1;
    }
    taskENTER_CRITICAL();
    if (s_cast.ctrl_len + len <= CAST_CTRL_CAP) {
        memcpy(s_cast.ctrl_buf + s_cast.ctrl_len, data, len);
        s_cast.ctrl_len = (uint16_t)(s_cast.ctrl_len + len);
        taskEXIT_CRITICAL();
        if (s_rx_sem) xSemaphoreGive(s_rx_sem);
        return (int)len;
    }
    taskEXIT_CRITICAL();
    return -1;
}

/* ---------- Outbound blocking TCP client (for mbedTLS / HTTP(S)) ---------- */

#ifdef EPASS_BIGSCREEN_LITE
#define NETC_RX_RING_SIZE  (128U * 1024U)
#else
#define NETC_RX_RING_SIZE  (64U * 1024U)
#endif
#define NETC_TX_BUF_SIZE   (4096U)

typedef enum {
    NETC_CMD_NONE = 0,
    NETC_CMD_CONNECT,
    NETC_CMD_ACQUIRE_TUNNEL,
    NETC_CMD_SEND,
    NETC_CMD_CLOSE,
} netc_cmd_t;

typedef struct {
    SemaphoreHandle_t lock;
    SemaphoreHandle_t done_sem;
    SemaphoreHandle_t rx_sem;

    volatile netc_cmd_t cmd;
    char      host[128];
    uint16_t  port;
    int       cmd_res;

    uint8_t   tx_buf[NETC_TX_BUF_SIZE];
    uint16_t  tx_len;
    uint16_t  tx_sent;

    struct tcp_pcb *pcb;
    bool      connected;
    bool      eof;
    bool      err_flag;

    uint8_t  *rx_ring;
    uint32_t  rx_head;
    uint32_t  rx_tail;
    uint32_t  rx_pending_recved;
} netc_t;

static netc_t s_netc[NET_TCP_MAX_CH];

/* ---------- Reverse TCP Tunnel Pool (:9002, PC dials OUTBOUND -> Device) ---------- */
#define TUN_POOL_CAP 6

static struct tcp_pcb *s_tun_listen = NULL;
static struct tcp_pcb *s_tun_pool[TUN_POOL_CAP];
static int             s_tun_count = 0;
static int             s_tun_waiter_ch = -1;

static void tun_pool_remove(struct tcp_pcb *pcb)
{
    for (int i = 0; i < s_tun_count; i++) {
        if (s_tun_pool[i] == pcb) {
            for (int j = i; j + 1 < s_tun_count; j++) {
                s_tun_pool[j] = s_tun_pool[j + 1];
            }
            s_tun_pool[--s_tun_count] = NULL;
            break;
        }
    }
}

static void tun_pool_close_by_ip(const ip4_addr_t *local_ip)
{
    if (!local_ip || ip4_addr_isany_val(*local_ip)) {
        return;
    }
    int i = 0;
    while (i < s_tun_count) {
        struct tcp_pcb *p = s_tun_pool[i];
        if (p && ip4_addr_cmp(ip_2_ip4(&p->local_ip), local_ip)) {
            tun_pool_remove(p);
            tcp_arg(p, NULL);
            tcp_recv(p, NULL);
            tcp_err(p, NULL);
            (void)tcp_close(p);
        } else {
            i++;
        }
    }
}

static void tun_pool_close_all(void)
{
    for (int i = 0; i < s_tun_count; i++) {
        if (s_tun_pool[i]) {
            tcp_arg(s_tun_pool[i], NULL);
            tcp_recv(s_tun_pool[i], NULL);
            tcp_err(s_tun_pool[i], NULL);
            (void)tcp_close(s_tun_pool[i]);
            s_tun_pool[i] = NULL;
        }
    }
    s_tun_count = 0;
}

static void tun_idle_err_cb(void *arg, err_t err)
{
    (void)err;
    tun_pool_remove((struct tcp_pcb *)arg);
}

static err_t tun_idle_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !p) {
        if (p) pbuf_free(p);
        tun_pool_remove(tpcb);
        tcp_arg(tpcb, NULL);
        tcp_recv(tpcb, NULL);
        tcp_err(tpcb, NULL);
        (void)tcp_close(tpcb);
        return ERR_OK;
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static void netc_attach_tunnel_pcb(netc_t *c, struct tcp_pcb *pcb);

static err_t tun_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !newpcb) return ERR_VAL;
    tcp_nagle_disable(newpcb);

    if (s_tun_waiter_ch >= 0 && s_tun_waiter_ch < NET_TCP_MAX_CH) {
        int ch = s_tun_waiter_ch;
        s_tun_waiter_ch = -1;
        netc_attach_tunnel_pcb(&s_netc[ch], newpcb);
        return ERR_OK;
    }

    if (s_tun_count >= TUN_POOL_CAP) {
        struct tcp_pcb *old = s_tun_pool[0];
        tun_pool_remove(old);
        tcp_arg(old, NULL);
        tcp_recv(old, NULL);
        tcp_err(old, NULL);
        (void)tcp_close(old);
    }
    s_tun_pool[s_tun_count++] = newpcb;
    tcp_arg(newpcb, newpcb);
    tcp_recv(newpcb, tun_idle_recv_cb);
    tcp_err(newpcb, tun_idle_err_cb);
    return ERR_OK;
}

bool net_tunnel_has_peer(void)
{
    return s_tun_count > 0;
}

static void netc_init_once(netc_t *c)
{
    if (!c->lock) {
        c->lock     = xSemaphoreCreateMutex();
        c->done_sem = xSemaphoreCreateBinary();
        c->rx_sem   = xSemaphoreCreateBinary();
    }
}

static void netc_abort_in_net_task(netc_t *c, bool signal_done)
{
    if (c->pcb) {
        tcp_arg(c->pcb, NULL);
        tcp_recv(c->pcb, NULL);
        tcp_sent(c->pcb, NULL);
        tcp_err(c->pcb, NULL);
        (void)tcp_close(c->pcb);
        c->pcb = NULL;
    }
    taskENTER_CRITICAL();
    c->connected = false;
    c->eof = true;
    c->rx_pending_recved = 0U;
    taskEXIT_CRITICAL();
    if (c->rx_sem) xSemaphoreGive(c->rx_sem);
    if (signal_done && c->done_sem) xSemaphoreGive(c->done_sem);
}

static void netc_err_cb(void *arg, err_t err)
{
    netc_t *c = (netc_t *)arg;
    (void)err;
    if (!c) return;
    c->pcb = NULL;
    taskENTER_CRITICAL();
    c->connected = false;
    c->eof = true;
    c->err_flag = true;
    taskEXIT_CRITICAL();
    c->cmd_res = -1;
    if (c->rx_sem) xSemaphoreGive(c->rx_sem);
    if (c->done_sem) xSemaphoreGive(c->done_sem);
}

static err_t netc_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    netc_t *c = (netc_t *)arg;
    if (!c || err != ERR_OK || tpcb != c->pcb) {
        if (p) pbuf_free(p);
        return ERR_OK;
    }
    if (!p) {
        netc_abort_in_net_task(c, false);
        return ERR_OK;
    }
    if (!c->rx_ring) {
        tcp_recved(tpcb, p->tot_len);
        pbuf_free(p);
        return ERR_OK;
    }
    uint32_t len = p->tot_len;
    uint32_t free_sz;
    taskENTER_CRITICAL();
    free_sz = NETC_RX_RING_SIZE - (c->rx_head - c->rx_tail);
    taskEXIT_CRITICAL();
    if (len > free_sz) {
        return ERR_MEM;
    }
    uint32_t h = c->rx_head & (NETC_RX_RING_SIZE - 1U);
    uint32_t first = NETC_RX_RING_SIZE - h;
    if (first >= len) {
        pbuf_copy_partial(p, c->rx_ring + h, (u16_t)len, 0);
    } else {
        pbuf_copy_partial(p, c->rx_ring + h, (u16_t)first, 0);
        pbuf_copy_partial(p, c->rx_ring, (u16_t)(len - first), (u16_t)first);
    }
    taskENTER_CRITICAL();
    c->rx_head += len;
    if (free_sz - len >= 1460U) {
        taskEXIT_CRITICAL();
        tcp_recved(tpcb, (u16_t)len);
    } else {
        c->rx_pending_recved += len;
        taskEXIT_CRITICAL();
    }
    pbuf_free(p);
    if (c->rx_sem) xSemaphoreGive(c->rx_sem);
    return ERR_OK;
}

static err_t netc_connected_cb(void *arg, struct tcp_pcb *tpcb, err_t err)
{
    netc_t *c = (netc_t *)arg;
    if (!c || err != ERR_OK || tpcb != c->pcb) {
        if (c) {
            c->cmd_res = -1;
            netc_abort_in_net_task(c, true);
        }
        return ERR_OK;
    }
    c->connected = true;
    c->cmd_res = 0;
    xSemaphoreGive(c->done_sem);
    return ERR_OK;
}

static void netc_attach_tunnel_pcb(netc_t *c, struct tcp_pcb *pcb)
{
    c->pcb = pcb;
    taskENTER_CRITICAL();
    c->rx_head = 0U;
    c->rx_tail = 0U;
    c->eof = false;
    c->err_flag = false;
    c->rx_pending_recved = 0U;
    c->connected = true;
    taskEXIT_CRITICAL();
    tcp_arg(pcb, c);
    tcp_recv(pcb, netc_recv_cb);
    tcp_err(pcb, netc_err_cb);
    c->cmd_res = 0;
    if (c->done_sem) xSemaphoreGive(c->done_sem);
}

static void netc_start_tcp_connect_ip(netc_t *c, const ip_addr_t *ip)
{
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb) {
        c->cmd_res = -1;
        xSemaphoreGive(c->done_sem);
        return;
    }
    c->pcb = pcb;
    tcp_nagle_disable(pcb);
    tcp_arg(pcb, c);
    tcp_recv(pcb, netc_recv_cb);
    tcp_err(pcb, netc_err_cb);
    err_t e = tcp_connect(pcb, ip, c->port, netc_connected_cb);
    if (e != ERR_OK) {
        c->cmd_res = -1;
        netc_abort_in_net_task(c, true);
    }
}

static void netc_dns_found_cb(const char *name, const ip_addr_t *ipaddr, void *cb_arg)
{
    netc_t *c = (netc_t *)cb_arg;
    (void)name;
    if (!c) return;
    if (!ipaddr) {
        c->cmd_res = -2;
        xSemaphoreGive(c->done_sem);
        return;
    }
    netc_start_tcp_connect_ip(c, ipaddr);
}

static void netc_pump_in_net_task(void)
{
    /* Flush pending TCP receive window credits for cast & client */
    if (s_cast.close_req) {
        s_cast.close_req = false;
        cast_close_client_in_net_task();
    }
    if (s_cast.client_pcb) {
        uint32_t pr = 0;
        taskENTER_CRITICAL();
        if (s_cast.pending_recved > 0U &&
            cast_ring_free_locked() >= (64U * 1024U)) {
            pr = s_cast.pending_recved;
            s_cast.pending_recved = 0U;
        }
        taskEXIT_CRITICAL();
        if (pr > 0U) {
            while (pr > 0U) {
                u16_t chunk = (pr > 32768U) ? 32768U : (u16_t)pr;
                tcp_recved(s_cast.client_pcb, chunk);
                pr -= chunk;
            }
        }
        uint8_t ctmp[CAST_CTRL_CAP];
        uint16_t clen = 0;
        taskENTER_CRITICAL();
        if (s_cast.ctrl_len > 0U) {
            clen = s_cast.ctrl_len;
            memcpy(ctmp, s_cast.ctrl_buf, clen);
            s_cast.ctrl_len = 0U;
        }
        taskEXIT_CRITICAL();
        if (clen > 0U) {
            if (tcp_write(s_cast.client_pcb, ctmp, clen, TCP_WRITE_FLAG_COPY) == ERR_OK) {
                (void)tcp_output(s_cast.client_pcb);
            }
        }
    }

    for (int ch = 0; ch < NET_TCP_MAX_CH; ch++) {
        netc_t *c = &s_netc[ch];
        if (c->pcb && c->rx_pending_recved > 0U) {
            uint32_t free_sz, pr = 0U;
            taskENTER_CRITICAL();
            free_sz = NETC_RX_RING_SIZE - (c->rx_head - c->rx_tail);
            if (free_sz >= 1460U) {
                pr = (c->rx_pending_recved <= free_sz) ? c->rx_pending_recved : free_sz;
                c->rx_pending_recved -= pr;
            }
            taskEXIT_CRITICAL();
            while (pr > 0U) {
                u16_t chunk = (pr > 32768U) ? 32768U : (u16_t)pr;
                tcp_recved(c->pcb, chunk);
                pr -= chunk;
            }
        }

        netc_cmd_t cmd = c->cmd;
        if (cmd == NETC_CMD_NONE) continue;
        c->cmd = NETC_CMD_NONE;

        if (cmd == NETC_CMD_CLOSE) {
            if (s_tun_waiter_ch == ch) s_tun_waiter_ch = -1;
            netc_abort_in_net_task(c, true);
        } else if (cmd == NETC_CMD_ACQUIRE_TUNNEL) {
            netc_abort_in_net_task(c, false);
            if (s_tun_count > 0) {
                struct tcp_pcb *pcb = s_tun_pool[--s_tun_count];
                s_tun_pool[s_tun_count] = NULL;
                netc_attach_tunnel_pcb(c, pcb);
            } else {
                s_tun_waiter_ch = ch;
            }
        } else if (cmd == NETC_CMD_CONNECT) {
            netc_abort_in_net_task(c, false);
            taskENTER_CRITICAL();
            c->rx_head = 0U;
            c->rx_tail = 0U;
            c->eof = false;
            c->err_flag = false;
            c->rx_pending_recved = 0U;
            taskEXIT_CRITICAL();

            ip_addr_t ip;
            if (ip4addr_aton(c->host, ip_2_ip4(&ip))) {
                netc_start_tcp_connect_ip(c, &ip);
            } else {
                err_t de = dns_gethostbyname(c->host, &ip, netc_dns_found_cb, c);
                if (de == ERR_OK) {
                    netc_start_tcp_connect_ip(c, &ip);
                } else if (de != ERR_INPROGRESS) {
                    c->cmd_res = -2;
                    xSemaphoreGive(c->done_sem);
                }
            }
        } else if (cmd == NETC_CMD_SEND) {
            if (!c->pcb || !c->connected) {
                c->cmd_res = -1;
                xSemaphoreGive(c->done_sem);
                continue;
            }
            u16_t sndbuf = tcp_sndbuf(c->pcb);
            u16_t chunk = (c->tx_len <= sndbuf) ? c->tx_len : sndbuf;
            if (chunk == 0U) {
                c->cmd_res = 0;
            } else {
                err_t we = tcp_write(c->pcb, c->tx_buf, chunk, TCP_WRITE_FLAG_COPY);
                if (we == ERR_OK) {
                    (void)tcp_output(c->pcb);
                    c->cmd_res = (int)chunk;
                } else {
                    c->cmd_res = (we == ERR_MEM) ? 0 : -1;
                }
            }
            xSemaphoreGive(c->done_sem);
        }
    }
}

int net_tcp_connect_ch(int ch, const char *host_or_ip, uint16_t port, uint32_t timeout_ms)
{
    if (ch < 0 || ch >= NET_TCP_MAX_CH || !host_or_ip || !host_or_ip[0] || !s_lwip_inited ||
        (!s_net_active && !s_wifi_applied_link)) {
        return -1;
    }
    netc_t *c = &s_netc[ch];
    netc_init_once(c);
    xSemaphoreTake(c->lock, portMAX_DELAY);
    if (!c->rx_ring) {
        c->rx_ring = (uint8_t *)malloc(NETC_RX_RING_SIZE);
        if (!c->rx_ring) {
            xSemaphoreGive(c->lock);
            return -1;
        }
    }
    (void)xSemaphoreTake(c->done_sem, 0);
    snprintf(c->host, sizeof(c->host), "%s", host_or_ip);
    c->port = port;
    c->cmd_res = -1;
    c->cmd = NETC_CMD_CONNECT;
    if (s_rx_sem) xSemaphoreGive(s_rx_sem);

    int rc = -1;
    if (xSemaphoreTake(c->done_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        rc = c->cmd_res;
    } else {
        c->cmd = NETC_CMD_CLOSE;
        if (s_rx_sem) xSemaphoreGive(s_rx_sem);
        (void)xSemaphoreTake(c->done_sem, pdMS_TO_TICKS(200));
        rc = -3;
    }
    xSemaphoreGive(c->lock);
    return rc;
}

int net_tunnel_acquire_ch(int ch, uint32_t timeout_ms)
{
    if (ch < 0 || ch >= NET_TCP_MAX_CH || !s_lwip_inited ||
        (!s_net_active && !s_wifi_applied_link)) {
        return -1;
    }
    netc_t *c = &s_netc[ch];
    netc_init_once(c);
    xSemaphoreTake(c->lock, portMAX_DELAY);
    if (!c->rx_ring) {
        c->rx_ring = (uint8_t *)malloc(NETC_RX_RING_SIZE);
        if (!c->rx_ring) {
            xSemaphoreGive(c->lock);
            return -1;
        }
    }
    (void)xSemaphoreTake(c->done_sem, 0);
    c->cmd_res = -1;
    c->cmd = NETC_CMD_ACQUIRE_TUNNEL;
    if (s_rx_sem) xSemaphoreGive(s_rx_sem);

    int rc = -1;
    if (xSemaphoreTake(c->done_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        rc = c->cmd_res;
    } else {
        c->cmd = NETC_CMD_CLOSE;
        if (s_rx_sem) xSemaphoreGive(s_rx_sem);
        (void)xSemaphoreTake(c->done_sem, pdMS_TO_TICKS(200));
        rc = -3;
    }
    xSemaphoreGive(c->lock);
    return rc;
}

int net_tcp_send_ch(int ch, const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    if (ch < 0 || ch >= NET_TCP_MAX_CH || !data || len == 0U) return -1;
    netc_t *c = &s_netc[ch];
    if (!c->connected) return -1;
    netc_init_once(c);
    xSemaphoreTake(c->lock, portMAX_DELAY);
    uint64_t deadline = bsp_timer_get_us64() + (uint64_t)timeout_ms * 1000ULL;
    size_t total = 0;
    while (total < len) {
        if (!c->connected || c->err_flag) {
            xSemaphoreGive(c->lock);
            return (total > 0) ? (int)total : -1;
        }
        size_t chunk = len - total;
        if (chunk > NETC_TX_BUF_SIZE) chunk = NETC_TX_BUF_SIZE;
        memcpy(c->tx_buf, data + total, chunk);
        c->tx_len = (uint16_t)chunk;
        (void)xSemaphoreTake(c->done_sem, 0);
        c->cmd = NETC_CMD_SEND;
        if (s_rx_sem) xSemaphoreGive(s_rx_sem);
        if (xSemaphoreTake(c->done_sem, pdMS_TO_TICKS(500)) != pdTRUE || c->cmd_res < 0) {
            xSemaphoreGive(c->lock);
            return (total > 0) ? (int)total : -1;
        }
        if (c->cmd_res == 0) {
            if (bsp_timer_get_us64() >= deadline) break;
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        total += (size_t)c->cmd_res;
    }
    xSemaphoreGive(c->lock);
    return (int)total;
}

int net_tcp_recv_ch(int ch, uint8_t *buf, size_t max_len, uint32_t timeout_ms)
{
    if (ch < 0 || ch >= NET_TCP_MAX_CH || !buf || max_len == 0U) return -1;
    netc_t *c = &s_netc[ch];
    if (!c->rx_ring) return -1;
    uint64_t deadline = bsp_timer_get_us64() + (uint64_t)timeout_ms * 1000ULL;
    for (;;) {
        uint32_t avail;
        bool eof;
        taskENTER_CRITICAL();
        avail = c->rx_head - c->rx_tail;
        eof = c->eof;
        taskEXIT_CRITICAL();

        if (avail > 0U) {
            uint32_t take = (avail < (uint32_t)max_len) ? avail : (uint32_t)max_len;
            uint32_t t = c->rx_tail & (NETC_RX_RING_SIZE - 1U);
            uint32_t first = NETC_RX_RING_SIZE - t;
            if (first >= take) {
                memcpy(buf, c->rx_ring + t, take);
            } else {
                memcpy(buf, c->rx_ring + t, first);
                memcpy(buf + first, c->rx_ring, take - first);
            }
            bool wake = false;
            taskENTER_CRITICAL();
            c->rx_tail += take;
            if (c->rx_pending_recved > 0U) wake = true;
            taskEXIT_CRITICAL();
            if (wake && s_rx_sem) xSemaphoreGive(s_rx_sem);
            return (int)take;
        }
        if (eof) return 0;
        uint64_t now = bsp_timer_get_us64();
        if (now >= deadline) return -2;
        uint32_t rem = (uint32_t)((deadline - now) / 1000ULL);
        if (rem == 0U) rem = 1U;
        if (rem > 20U) rem = 20U;
        (void)xSemaphoreTake(c->rx_sem, pdMS_TO_TICKS(rem));
    }
}

size_t net_tcp_rx_avail_ch(int ch)
{
    if (ch < 0 || ch >= NET_TCP_MAX_CH) return 0U;
    netc_t *c = &s_netc[ch];
    if (!c->rx_ring) return 0U;
    uint32_t avail;
    taskENTER_CRITICAL();
    avail = c->rx_head - c->rx_tail;
    taskEXIT_CRITICAL();
    return (size_t)avail;
}

void net_tcp_close_ch(int ch)
{
    if (ch < 0 || ch >= NET_TCP_MAX_CH) return;
    netc_t *c = &s_netc[ch];
    if (!c->lock) return;
    xSemaphoreTake(c->lock, portMAX_DELAY);
    (void)xSemaphoreTake(c->done_sem, 0);
    c->cmd = NETC_CMD_CLOSE;
    if (s_rx_sem) xSemaphoreGive(s_rx_sem);
    (void)xSemaphoreTake(c->done_sem, pdMS_TO_TICKS(300));
    if (c->rx_ring) {
        free(c->rx_ring);
        c->rx_ring = NULL;
    }
    xSemaphoreGive(c->lock);
}

int net_tcp_connect(const char *host_or_ip, uint16_t port, uint32_t timeout_ms)
{
    return net_tcp_connect_ch(0, host_or_ip, port, timeout_ms);
}

int net_tunnel_acquire(uint32_t timeout_ms)
{
    return net_tunnel_acquire_ch(0, timeout_ms);
}

int net_tcp_send(const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    return net_tcp_send_ch(0, data, len, timeout_ms);
}

int net_tcp_recv(uint8_t *buf, size_t max_len, uint32_t timeout_ms)
{
    return net_tcp_recv_ch(0, buf, max_len, timeout_ms);
}

void net_tcp_close(void)
{
    net_tcp_close_ch(0);
}

/* ---------- LwIP poll task ---------- */

static void net_task_entry(void *arg)
{
    (void)arg;
    bool applied_active = false;
    for (;;) {
        (void)xSemaphoreTake(s_rx_sem, pdMS_TO_TICKS(5));
        bool want = s_net_active;
        if (want != applied_active) {
            applied_active = want;
            if (want) {
                netif_set_link_up(&s_netif);
                if (!s_wifi_applied_link || ip4_addr_isany_val(*netif_ip4_addr(&s_wifi_netif))) {
                    netif_set_default(&s_netif);
                }
            } else {
                netif_set_link_down(&s_netif);
                if (s_cast.client_pcb) {
                    cast_close_client_in_net_task();
                }
                if (!s_wifi_applied_link) {
                    for (int i = 0; i < NET_TCP_MAX_CH; i++) {
                        if (s_netc[i].pcb) {
                            netc_abort_in_net_task(&s_netc[i], true);
                        }
                    }
                    tun_pool_close_all();
                    s_tun_waiter_ch = -1;
                } else {
                    tun_pool_close_by_ip(netif_ip4_addr(&s_netif));
                }
            }
        }
        bool want_wifi = s_wifi_registered && s_wifi_want_link;
        if (want_wifi != s_wifi_applied_link) {
            s_wifi_applied_link = want_wifi;
            if (want_wifi) {
                memcpy(s_wifi_netif.hwaddr, s_wifi_mac, 6);
                netif_set_up(&s_wifi_netif);
                netif_set_link_up(&s_wifi_netif);
                (void)dhcp_start(&s_wifi_netif);
                printf("[net] wl0 link UP -> DHCP Client started\n");
            } else {
                tun_pool_close_by_ip(netif_ip4_addr(&s_wifi_netif));
                dhcp_stop(&s_wifi_netif);
                netif_set_link_down(&s_wifi_netif);
                netif_set_down(&s_wifi_netif);
                netif_set_addr(&s_wifi_netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
                netif_set_default(&s_netif);
                if (!applied_active) {
                    for (int i = 0; i < NET_TCP_MAX_CH; i++) {
                        if (s_netc[i].pcb) {
                            netc_abort_in_net_task(&s_netc[i], true);
                        }
                    }
                    tun_pool_close_all();
                    s_tun_waiter_ch = -1;
                }
                printf("[net] wl0 link DOWN\n");
            }
        }
        if (applied_active) {
            struct pbuf *p;
            while ((p = usbd_rndis_eth_rx()) != NULL) {
                s_rx_pkts++;
                if (s_netif.input(p, &s_netif) != ERR_OK) {
                    pbuf_free(p);
                }
            }
        }
        if (s_wifi_applied_link) {
            while (s_wifi_rx_tail != s_wifi_rx_head) {
                uint32_t idx = s_wifi_rx_tail & (NET_WIFI_RX_SLOTS - 1U);
                uint16_t flen = s_wifi_rx_ring[idx].len;
                struct pbuf *p = pbuf_alloc(PBUF_RAW, flen, PBUF_POOL);
                if (p) {
                    pbuf_take(p, s_wifi_rx_ring[idx].data, flen);
                    s_wifi_rx_tail++;
                    s_wifi_rx_pkts++;
                    if (s_wifi_netif.input(p, &s_wifi_netif) != ERR_OK) {
                        pbuf_free(p);
                    }
                } else {
                    s_wifi_rx_tail++;
                    s_wifi_rx_drop++;
                }
            }
        }
        if (applied_active || s_wifi_applied_link) {
            netc_pump_in_net_task();
            sys_check_timeouts();
        }
    }
}

void net_service_init(const uint8_t host_mac[6])
{
    if (s_lwip_inited) {
        if (host_mac) {
            memcpy(s_dev_mac, host_mac, 6);
            s_dev_mac[5] = (uint8_t)(~host_mac[5]);
            memcpy(s_netif.hwaddr, s_dev_mac, 6);
        }
        return;
    }
    if (host_mac) {
        memcpy(s_dev_mac, host_mac, 6);
        s_dev_mac[5] = (uint8_t)(~host_mac[5]); /* device MAC must differ from host */
    }
    s_rx_sem = xSemaphoreCreateBinary();
    s_tx_sem = xSemaphoreCreateBinary();

    lwip_init();

    ip4_addr_t ipaddr, netmask, gw;
    IP4_ADDR(&ipaddr, 192, 168, 7, 1);
    IP4_ADDR(&netmask, 255, 255, 255, 0);
    IP4_ADDR(&gw, 192, 168, 7, 2);

    netif_add(&s_netif, &ipaddr, &netmask, &gw, NULL, rndis_netif_init_cb, ethernet_input);
    netif_set_default(&s_netif);
    netif_set_up(&s_netif);
    netif_set_link_down(&s_netif);

    /* Secondary Wi-Fi netif (wl0, DHCP Client) - stays down until wifi_sta joins */
    netif_add(&s_wifi_netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4,
              NULL, wifi_netif_init_cb, ethernet_input);
    netif_set_status_callback(&s_wifi_netif, wifi_status_cb);
    netif_set_down(&s_wifi_netif);
    netif_set_link_down(&s_wifi_netif);

    /* Public DNS for outbound ICS internet (e.g. on-device mbedTLS Bilibili) */
    ip_addr_t dns0, dns1;
    IP_ADDR4(&dns0, 223, 5, 5, 5);
    IP_ADDR4(&dns1, 114, 114, 114, 114);
    dns_setserver(0, &dns0);
    dns_setserver(1, &dns1);

    dhcp_server_start();

    struct tcp_pcb *tel_pcb = tcp_new();
    if (tel_pcb && tcp_bind(tel_pcb, IP_ADDR_ANY, 23) == ERR_OK) {
        tel_pcb = tcp_listen(tel_pcb);
        tcp_accept(tel_pcb, telnet_accept_cb);
    }

    struct tcp_pcb *http_pcb = tcp_new();
    if (http_pcb && tcp_bind(http_pcb, IP_ADDR_ANY, 80) == ERR_OK) {
        http_pcb = tcp_listen(http_pcb);
        tcp_accept(http_pcb, http_accept_cb);
    }

    s_pcmon_pcb = udp_new();
    if (s_pcmon_pcb && udp_bind(s_pcmon_pcb, IP_ADDR_ANY, NET_PCMON_UDP_PORT) == ERR_OK) {
        udp_recv(s_pcmon_pcb, pcmon_udp_recv_cb, NULL);
    }

    struct tcp_pcb *cast_pcb = tcp_new();
    if (cast_pcb && tcp_bind(cast_pcb, IP_ADDR_ANY, NET_CAST_TCP_PORT) == ERR_OK) {
        s_cast.listen_pcb = tcp_listen(cast_pcb);
        tcp_accept(s_cast.listen_pcb, cast_accept_cb);
    }

    struct tcp_pcb *tun_pcb = tcp_new();
    if (tun_pcb && tcp_bind(tun_pcb, IP_ADDR_ANY, NET_TUNNEL_TCP_PORT) == ERR_OK) {
        s_tun_listen = tcp_listen(tun_pcb);
        tcp_accept(s_tun_listen, tun_accept_cb);
    }

    (void)xTaskCreate(net_task_entry, "lwip_net", 6144, NULL, 5, &s_net_task);
    s_lwip_inited = true;
    printf("[net] LwIP + DHCP(192.168.7.1) + HTTP(:80) + Cast(:9000) + PCMon(:9001) + RevTun(:9002) ready\n");
}

void net_service_set_active(bool active)
{
    /* Safe to call from USB OTG ISR: defer netif_set_link_up/down to lwip_net task */
    s_net_active = active;
    net_service_notify_rx_from_isr();
}

void net_service_notify_rx_from_isr(void)
{
    if (!s_rx_sem) return;
    BaseType_t woken = pdFALSE;
    if (xPortIsInsideInterrupt()) {
        xSemaphoreGiveFromISR(s_rx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    } else {
        xSemaphoreGive(s_rx_sem);
    }
}

void net_service_notify_tx_done_from_isr(void)
{
    if (!s_tx_sem) return;
    BaseType_t woken = pdFALSE;
    if (xPortIsInsideInterrupt()) {
        xSemaphoreGiveFromISR(s_tx_sem, &woken);
        portYIELD_FROM_ISR(woken);
    } else {
        xSemaphoreGive(s_tx_sem);
    }
}

void net_service_wifi_register(const uint8_t mac[6], net_wifi_tx_fn_t tx_fn, void *ctx)
{
    if (!s_lwip_inited) {
        net_service_init(NULL);
    }
    if (mac) {
        memcpy(s_wifi_mac, mac, 6);
        memcpy(s_wifi_netif.hwaddr, s_wifi_mac, 6);
    }
    s_wifi_tx_fn = tx_fn;
    s_wifi_tx_ctx = ctx;
    s_wifi_registered = true;
}

void net_service_wifi_set_link(bool up)
{
    s_wifi_want_link = up;
    net_service_notify_rx_from_isr();
}

void net_service_wifi_rx_eth(const uint8_t *eth_frame, uint16_t len)
{
    if (!eth_frame || len == 0U || len > NET_WIFI_RX_MTU || !s_wifi_applied_link) {
        return;
    }
    uint32_t used = s_wifi_rx_head - s_wifi_rx_tail;
    if (used >= NET_WIFI_RX_SLOTS) {
        s_wifi_rx_drop++;
        return;
    }
    uint32_t idx = s_wifi_rx_head & (NET_WIFI_RX_SLOTS - 1U);
    s_wifi_rx_ring[idx].len = len;
    memcpy(s_wifi_rx_ring[idx].data, eth_frame, len);
    s_wifi_rx_head++;
    net_service_notify_rx_from_isr();
}

bool net_service_wifi_get_ip(char *ip_buf, size_t ip_sz, char *gw_buf, size_t gw_sz)
{
    if (!s_lwip_inited || !s_wifi_applied_link || ip4_addr_isany_val(*netif_ip4_addr(&s_wifi_netif))) {
        if (ip_buf && ip_sz > 0U) snprintf(ip_buf, ip_sz, "0.0.0.0");
        if (gw_buf && gw_sz > 0U) snprintf(gw_buf, gw_sz, "0.0.0.0");
        return false;
    }
    if (ip_buf && ip_sz > 0U) ip4addr_ntoa_r(netif_ip4_addr(&s_wifi_netif), ip_buf, (int)ip_sz);
    if (gw_buf && gw_sz > 0U) ip4addr_ntoa_r(netif_ip4_gw(&s_wifi_netif), gw_buf, (int)gw_sz);
    return true;
}

void net_service_get_status(net_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    char wip[20];
    bool wifi_bound = net_service_wifi_get_ip(wip, sizeof(wip), NULL, 0);
    out->active = s_net_active || s_wifi_applied_link;
    out->link_up = (s_net_active || wifi_bound) && s_lwip_inited;
    if (wifi_bound) {
        snprintf(out->ip_str, sizeof(out->ip_str), "%s", wip);
    } else {
        snprintf(out->ip_str, sizeof(out->ip_str), "%s", s_net_active ? "192.168.7.1" : "offline");
    }
    snprintf(out->peer_ip_str, sizeof(out->peer_ip_str), "192.168.7.2");
    out->rx_packets = s_rx_pkts + s_wifi_rx_pkts;
    out->tx_packets = s_tx_pkts + s_wifi_tx_pkts;
    out->telnet_clients = s_telnet_clients;
    out->http_requests = s_http_requests;
}

bool net_service_is_busy(void)
{
    if (s_cast.active || s_cast.client_pcb != NULL || s_telnet_clients > 0U ||
        s_ota_job.running || s_ota_upload_active) {
        return true;
    }
    for (int i = 0; i < NET_TCP_MAX_CH; i++) {
        if (s_netc[i].connected || s_netc[i].cmd != NETC_CMD_NONE) {
            return true;
        }
    }
    if (s_last_http_us != 0ULL) {
        uint64_t now = bsp_timer_get_us64();
        if (now >= s_last_http_us && (now - s_last_http_us) < 2000000ULL) {
            return true;
        }
    }
    return false;
}

void net_service_format_summary(char *buf, size_t sz)
{
    if (!buf || sz == 0U) return;
    char wip[20], wgw[20];
    bool wbound = net_service_wifi_get_ip(wip, sizeof(wip), wgw, sizeof(wgw));
    if (!s_net_active && !s_wifi_applied_link) {
        snprintf(buf, sz, "RNDIS 与 Wi-Fi 均未连接\n切换 USB 为 RNDIS 或执行 wifi join <ssid> [pass]");
        return;
    }
    snprintf(buf, sz,
             "rn0(RNDIS): %s (RX=%lu TX=%lu dhcp=%lu/%lu)\n"
             "wl0(Wi-Fi): %s%s%s (RX=%lu TX=%lu drop=%lu)\n"
             "Telnet(:23)=%lu HTTP(:80)=%lu",
             s_net_active ? "192.168.7.1/24" : "down",
             (unsigned long)s_rx_pkts, (unsigned long)s_tx_pkts,
             (unsigned long)s_dhcp_rx, (unsigned long)s_dhcp_tx,
             s_wifi_applied_link ? (wbound ? wip : "DHCP...") : "down",
             wbound ? " gw=" : "", wbound ? wgw : "",
             (unsigned long)s_wifi_rx_pkts, (unsigned long)s_wifi_tx_pkts,
             (unsigned long)s_wifi_rx_drop,
             (unsigned long)s_telnet_clients,
             (unsigned long)s_http_requests);
}
