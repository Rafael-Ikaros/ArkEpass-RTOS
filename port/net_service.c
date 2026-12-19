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
#include "bsp_timer.h"
#include "cli_shell.h"
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "lwip/udp.h"
#include "netif/etharp.h"
#include "operator_catalog.h"
#include "prts/prts.h"
#include "screenshot_rtos.h"
#include "soft_clock.h"
#include "syscfg.h"
#include "usbd_core.h"
#include "usbd_rndis.h"
#include "vfs_storage.h"

extern prts_t g_prts;

/* LwIP sys_now() millisecond timer */
uint32_t sys_now(void)
{
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}

static struct netif s_netif;
static bool s_lwip_inited = false;
static volatile bool s_net_active = false;
static uint8_t s_dev_mac[6] = { 0x02, 0xE5, 0x50, 0x00, 0x01, 0x01 };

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
    uint8_t row_bgr[SCREENSHOT_W * 3U];
    while (bs->next_y >= 0) {
        if (tcp_sndbuf(tpcb) < (u16_t)sizeof(row_bgr)) {
            break;
        }
        screenshot_composite_row_bgr(&bs->sc, (uint32_t)bs->next_y, row_bgr, SCREENSHOT_W);
        err_t er = tcp_write(tpcb, row_bgr, (u16_t)sizeof(row_bgr), TCP_WRITE_FLAG_COPY);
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
    bs->next_y = (int32_t)SCREENSHOT_H - 1;

    char http_hdr[192];
    uint8_t bmp_hdr[54];
    screenshot_build_bmp_header(bmp_hdr, SCREENSHOT_W, SCREENSHOT_H);
    int hlen = snprintf(http_hdr, sizeof(http_hdr),
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: image/bmp\r\n"
                        "Content-Length: %u\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        (unsigned)SCREENSHOT_BMP_TOTAL_SIZE);

    tcp_arg(tpcb, bs);
    tcp_sent(tpcb, http_bmp_sent_cb);
    tcp_err(tpcb, http_bmp_err_cb);
    (void)tcp_write(tpcb, http_hdr, (u16_t)hlen, TCP_WRITE_FLAG_COPY);
    (void)tcp_write(tpcb, bmp_hdr, (u16_t)sizeof(bmp_hdr), TCP_WRITE_FLAG_COPY);
    http_bmp_pump(tpcb, bs);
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
    "<div class=card><b>Controls</b><br>"
    "<button onclick='syncTime()'>Sync PC Time</button>"
    "<button onclick='setBoot(0)'>Boot: Clean Logo</button>"
    "<button onclick='setBoot(1)'>Boot: srgnboot BIOS</button>"
    "<button onclick='reloadShot()'>Refresh Screen</button>"
    "<img id=shot src='/api/screenshot'></div>"
    "<div class=card><b>Operators</b><table id=ops></table></div>"
    "<script>"
    "async function load(){let s=await(await fetch('/api/status')).json();"
    "st.textContent=`CPU ${s.cpu_mhz}MHz | Bat ${s.bat_mv}mV (${s.bat_pct}%) | Time ${s.time} | BootStyle ${s.boot_style} | Op #${s.op_idx}`;"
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
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);

    s_http_requests++;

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
    } else if (strncmp(req, "GET /api/operators/select?idx=", 30) == 0) {
        int idx = atoi(req + 30);
        if (idx >= 0 && idx < g_prts.operator_count) {
            prts_request_set_operator(&g_prts, idx);
            snprintf(body, 3072, "{\"ok\":true,\"selected\":%d}\n", idx);
        } else {
            snprintf(body, 3072, "{\"ok\":false,\"error\":\"bad idx\"}\n");
        }
    } else if (strncmp(req, "GET /api/operators/delete?idx=", 30) == 0) {
        int idx = atoi(req + 30);
        int rc = operator_catalog_delete_index(idx);
        snprintf(body, 3072, "{\"ok\":%s,\"rc\":%d}\n", rc == 0 ? "true" : "false", rc);
    } else if (strncmp(req, "GET /api/operators", 18) == 0) {
        (void)operator_catalog_build_json(body, 3072);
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
                 "\"boot_style\":%u,\"time\":\"%s\","
                 "\"op_idx\":%d,\"op_count\":%d,\"rx\":%lu,\"tx\":%lu}\n",
                 (unsigned long)(bsp_ccu_get_cpu_hz() / 1000000UL),
                 (unsigned long long)(bsp_timer_get_us64() / 1000ULL),
                 (unsigned long)bi.voltage_mv, bi.percent,
                 bi.charging ? "true" : "false",
                 cfg ? (unsigned)cfg->boot_style : 0U,
                 tbuf,
                 g_prts.operator_index, g_prts.operator_count,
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

/* ---------- LwIP poll task ---------- */

static void net_task_entry(void *arg)
{
    (void)arg;
    bool applied_active = false;
    for (;;) {
        (void)xSemaphoreTake(s_rx_sem, pdMS_TO_TICKS(10));
        bool want = s_net_active;
        if (want != applied_active) {
            applied_active = want;
            if (want) {
                netif_set_link_up(&s_netif);
            } else {
                netif_set_link_down(&s_netif);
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
            sys_check_timeouts();
        }
    }
}

void net_service_init(const uint8_t host_mac[6])
{
    if (s_lwip_inited) {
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
    IP4_ADDR(&gw, 0, 0, 0, 0);

    netif_add(&s_netif, &ipaddr, &netmask, &gw, NULL, rndis_netif_init_cb, ethernet_input);
    netif_set_default(&s_netif);
    netif_set_up(&s_netif);
    netif_set_link_down(&s_netif);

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

    (void)xTaskCreate(net_task_entry, "lwip_net", 6144, NULL, 4, &s_net_task);
    s_lwip_inited = true;
    printf("[net] LwIP + DHCP(192.168.7.1) + Telnet(:23) + HTTP(:80) ready\n");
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

void net_service_get_status(net_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->active = s_net_active;
    out->link_up = s_net_active && s_lwip_inited;
    snprintf(out->ip_str, sizeof(out->ip_str), "%s", s_net_active ? "192.168.7.1" : "offline");
    snprintf(out->peer_ip_str, sizeof(out->peer_ip_str), "192.168.7.2");
    out->rx_packets = s_rx_pkts;
    out->tx_packets = s_tx_pkts;
    out->telnet_clients = s_telnet_clients;
    out->http_requests = s_http_requests;
}

void net_service_format_summary(char *buf, size_t sz)
{
    if (!buf || sz == 0U) return;
    if (!s_net_active) {
        snprintf(buf, sz, "RNDIS 网络未激活\n切换 USB 模式为 RNDIS 后将启用 192.168.7.1");
        return;
    }
    snprintf(buf, sz,
             "IP: 192.168.7.1/24 (DHCP->192.168.7.2)\n"
             "Telnet: 192.168.7.1:23 (clients=%lu)\n"
             "HTTP: http://192.168.7.1/ (req=%lu)\n"
             "RX=%lu TX=%lu (err=%lu tmo=%lu dhcp=%lu/%lu)",
             (unsigned long)s_telnet_clients,
             (unsigned long)s_http_requests,
             (unsigned long)s_rx_pkts,
             (unsigned long)s_tx_pkts,
             (unsigned long)s_tx_err,
             (unsigned long)s_tx_tmo,
             (unsigned long)s_dhcp_rx,
             (unsigned long)s_dhcp_tx);
}
