#include "xr819_hif.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "bsp_sdio.h"
#include "bsp_timer.h"
#include "romfs_assets.h"

/* ---------- XR819 Hardware I/O constants (verified from fifteenhex/xradio hwio.h) ---------- */
#define DPLL_INIT_VAL_XRADIO            0x0EC4F121UL
#define DOWNLOAD_FIFO_OFFSET            0x00004000UL
#define DOWNLOAD_FIFO_SIZE              0x00008000UL
#define DOWNLOAD_CTRL_OFFSET            0x0000FF80UL
#define DOWNLOAD_IMAGE_SIZE_REG         (DOWNLOAD_CTRL_OFFSET + 0x00UL)
#define DOWNLOAD_FLAGS_REG              (DOWNLOAD_CTRL_OFFSET + 0x04UL)
#define DOWNLOAD_PUT_REG                (DOWNLOAD_CTRL_OFFSET + 0x08UL)
#define DOWNLOAD_TRACE_PC_REG           (DOWNLOAD_CTRL_OFFSET + 0x0CUL)
#define DOWNLOAD_GET_REG                (DOWNLOAD_CTRL_OFFSET + 0x10UL)
#define DOWNLOAD_STATUS_REG             (DOWNLOAD_CTRL_OFFSET + 0x14UL)
#define DOWNLOAD_BLOCK_SIZE             1024U

#define DOWNLOAD_ARE_YOU_HERE           0x87654321UL
#define DOWNLOAD_I_AM_HERE              0x12345678UL
#define DOWNLOAD_PENDING                0xFFFFFFFFUL
#define DOWNLOAD_SUCCESS                0x00000000UL

#define AHB_MEMORY_ADDRESS              0x08000000UL
#define PAC_BASE_ADDRESS_SILICON        0x09000000UL
#define APB_ADDR(addr)                  (PAC_BASE_ADDRESS_SILICON + (addr))

#define HIF_CONFIG_REG_ID               0x0000U
#define HIF_CONTROL_REG_ID              0x0001U
#define HIF_IN_OUT_QUEUE_REG_ID         0x0002U
#define HIF_AHB_DPORT_REG_ID            0x0003U
#define HIF_SRAM_BASE_ADDR_REG_ID       0x0004U
#define HIF_SRAM_DPORT_REG_ID           0x0005U
#define HIF_TSET_GEN_R_W_REG_ID         0x0006U

#define HIF_CTRL_NEXT_LEN_MASK          0x0FFFU
#define HIF_CTRL_WUP_BIT                (1U << 12)
#define HIF_CTRL_RDY_BIT                (1U << 13)

#define HIF_CONFIG_ACCESS_MODE_BIT      (1UL << 10)
#define HIF_CONFIG_AHB_PFETCH_BIT       (1UL << 11)
#define HIF_CONFIG_CPU_CLK_DIS_BIT      (1UL << 12)
#define HIF_CONFIG_PFETCH_BIT           (1UL << 13)
#define HIF_CONFIG_CPU_RESET_BIT        (1UL << 14)
#define HIF_CONF_IRQ_RDY_ENABLE         ((1UL << 16) | (1UL << 17))

#define SDIO_ADDR17BIT(buf_id, reg_id) \
    ((((uint32_t)(buf_id) & 0x1FUL) << 7) | (((uint32_t)(reg_id) << 2) & 0x1FUL))

#define SDD_REF_FREQ_ELT_ID             0xC5U
#define WSM_TX_SEQ_MAX                  7U
#define WSM_CMD_BUF_MAX                 1664U
#define WSM_RX_BUF_MAX                  4096U
#define WSM_TX_QUEUE_DEPTH              12U
#define WSM_TX_SLOT_SIZE                1664U

typedef struct __attribute__((packed)) {
    uint16_t len;
    uint16_t id;
} wsm_hdr_t;

typedef struct __attribute__((packed)) {
    wsm_hdr_t hdr;
    uint32_t  packet_id;
    uint8_t   max_tx_rate;
    uint8_t   queue_id;
    uint8_t   more;
    uint8_t   flags;
    uint32_t  reserved;
    uint32_t  expire_time;
    uint32_t  ht_tx_params;
} wsm_tx_hdr_t;

typedef struct {
    uint16_t len;
    uint8_t  buf[WSM_TX_SLOT_SIZE];
} tx_slot_t;

static xr819_caps_t       s_caps;
static uint8_t            s_mac_addr[6] = { 0x02, 0xE5, 0x50, 0xB0, 0x01, 0x01 };
static uint8_t            s_buf_id_rx = 0;
static uint8_t            s_buf_id_tx = 0;
static uint8_t            s_wsm_tx_seq = 0;
static int                s_hw_bufs_used = 0;
static uint32_t           s_packet_id_seq = 1;
static volatile bool      s_bh_stop = false;
static volatile bool      s_init_busy = false;

static TaskHandle_t       s_bh_task = NULL;
static SemaphoreHandle_t  s_bh_sem = NULL;
static SemaphoreHandle_t  s_startup_sem = NULL;
static SemaphoreHandle_t  s_cmd_mtx = NULL;
static SemaphoreHandle_t  s_cmd_done_sem = NULL;
static QueueHandle_t      s_tx_q = NULL;

/* Pending WSM command slot (consumed by BH task) */
static volatile bool      s_cmd_pending = false;
static uint8_t            s_cmd_buf[WSM_CMD_BUF_MAX] __attribute__((aligned(4)));
static uint16_t           s_cmd_len = 0;
static uint16_t           s_cmd_expect_id = 0xFFFFU;
static int                s_cmd_status = -1;

/* RX scratch buffer owned exclusively by BH task */
static uint8_t            s_rx_buf[WSM_RX_BUF_MAX] __attribute__((aligned(4)));

/* Callbacks to upper STA layer */
static xr819_rx_cb_t        s_rx_cb = NULL;
static xr819_scan_done_cb_t s_scan_cb = NULL;
static xr819_event_cb_t     s_event_cb = NULL;
static void                *s_cb_ctx = NULL;

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* ---------- Low-level HIF register/memory I/O ---------- */

static int hif_raw_read(uint16_t reg_id, void *buf, size_t len, uint8_t buf_id)
{
    return bsp_sdio_cmd53_read(1U, SDIO_ADDR17BIT(buf_id, reg_id), true, buf, len);
}

static int hif_raw_write(uint16_t reg_id, const void *buf, size_t len, uint8_t buf_id)
{
    return bsp_sdio_cmd53_write(1U, SDIO_ADDR17BIT(buf_id, reg_id), true, buf, len);
}

static int hif_reg_read32(uint16_t reg_id, uint32_t *val)
{
    int rc = -1;
    bsp_sdio_lock();
    for (int retry = 0; retry < 3; retry++) {
        rc = hif_raw_read(reg_id, val, 4U, 0U);
        if (rc == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    bsp_sdio_unlock();
    return rc;
}

static int hif_reg_write32(uint16_t reg_id, uint32_t val)
{
    int rc = -1;
    bsp_sdio_lock();
    for (int retry = 0; retry < 3; retry++) {
        rc = hif_raw_write(reg_id, &val, 4U, 0U);
        if (rc == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    bsp_sdio_unlock();
    return rc;
}

static int hif_reg_read16(uint16_t reg_id, uint16_t *val)
{
    uint32_t v32 = 0U;
    int rc = hif_reg_read32(reg_id, &v32);
    if (rc == 0 && val) {
        *val = (uint16_t)(v32 & 0xFFFFU);
    }
    return rc;
}

static int hif_reg_write16(uint16_t reg_id, uint16_t val)
{
    return hif_reg_write32(reg_id, (uint32_t)val);
}

static int hif_apb_read(uint32_t addr, void *buf, size_t len)
{
    uint32_t cfg = 0U;
    int rc;

    bsp_sdio_lock();
    rc = hif_raw_write(HIF_SRAM_BASE_ADDR_REG_ID, &addr, 4U, 0U);
    if (rc != 0) goto out;

    rc = hif_raw_read(HIF_CONFIG_REG_ID, &cfg, 4U, 0U);
    if (rc != 0) goto out;

    cfg |= HIF_CONFIG_PFETCH_BIT;
    rc = hif_raw_write(HIF_CONFIG_REG_ID, &cfg, 4U, 0U);
    if (rc != 0) goto out;

    for (int i = 0; i < 20; i++) {
        rc = hif_raw_read(HIF_CONFIG_REG_ID, &cfg, 4U, 0U);
        if (rc != 0) goto out;
        if (!(cfg & HIF_CONFIG_PFETCH_BIT)) break;
        vTaskDelay(pdMS_TO_TICKS((uint32_t)(i > 0 ? i : 1)));
    }
    if (cfg & HIF_CONFIG_PFETCH_BIT) {
        rc = -10;
        goto out;
    }

    rc = hif_raw_read(HIF_SRAM_DPORT_REG_ID, buf, len, 0U);
out:
    bsp_sdio_unlock();
    return rc;
}

static int hif_apb_write(uint32_t addr, const void *buf, size_t len)
{
    int rc;
    bsp_sdio_lock();
    rc = hif_raw_write(HIF_SRAM_BASE_ADDR_REG_ID, &addr, 4U, 0U);
    if (rc == 0) {
        rc = hif_raw_write(HIF_SRAM_DPORT_REG_ID, buf, len, 0U);
    }
    bsp_sdio_unlock();
    return rc;
}

static int hif_apb_read32(uint32_t addr, uint32_t *val)
{
    return hif_apb_read(addr, val, 4U);
}

static int hif_apb_write32(uint32_t addr, uint32_t val)
{
    return hif_apb_write(addr, &val, 4U);
}

static int hif_data_read(void *buf, size_t len)
{
    int rc = -1;
    bsp_sdio_lock();
    for (int retry = 0; retry < 3; retry++) {
        rc = hif_raw_read(HIF_IN_OUT_QUEUE_REG_ID, buf, len, (uint8_t)(s_buf_id_rx + 1U));
        if (rc == 0) {
            s_buf_id_rx = (uint8_t)((s_buf_id_rx + 1U) & 3U);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    bsp_sdio_unlock();
    return rc;
}

static int hif_data_write(const void *buf, size_t len)
{
    int rc = -1;
    bsp_sdio_lock();
    for (int retry = 0; retry < 3; retry++) {
        rc = hif_raw_write(HIF_IN_OUT_QUEUE_REG_ID, buf, len, s_buf_id_tx);
        if (rc == 0) {
            s_buf_id_tx = (uint8_t)((s_buf_id_tx + 1U) & 31U);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    bsp_sdio_unlock();
    return rc;
}

/* ---------- SDD parser & 3-stage firmware download ---------- */

static uint32_t parse_sdd_dpll(const uint8_t *sdd, size_t sdd_len)
{
    if (!sdd || sdd_len < 4U) {
        return DPLL_INIT_VAL_XRADIO;
    }
    /* Skip first header element just like xradio_parse_sdd() */
    size_t pos = 2U + (size_t)sdd[1];
    while (pos + 2U <= sdd_len) {
        uint8_t id = sdd[pos];
        uint8_t len = sdd[pos + 1U];
        if (pos + 2U + (size_t)len > sdd_len) {
            break;
        }
        if (id == SDD_REF_FREQ_ELT_ID && len >= 2U) {
            uint16_t freq = rd_le16(&sdd[pos + 2U]);
            switch (freq) {
            case 0x32C8U: return 0x1D89D241UL;
            case 0x3E80U: return 0x000001E1UL;
            case 0x41A0U: return 0x124931C1UL;
            case 0x4B00U: return 0x00000191UL;
            case 0x5DC0U: return 0x00000141UL;
            case 0x6590U: return 0x0EC4F121UL;
            case 0x8340U: return 0x092490E1UL;
            case 0x9600U: return 0x100010C1UL;
            case 0x9C40U: return 0x000000C1UL;
            case 0xBB80U: return 0x000000A1UL;
            case 0xCB20U: return 0x07627091UL;
            default:      return DPLL_INIT_VAL_XRADIO;
            }
        }
        pos += 2U + (size_t)len;
    }
    return DPLL_INIT_VAL_XRADIO;
}

static int xr819_download_bootloader(const uint8_t *bl, size_t bl_len)
{
    uint32_t addr = AHB_MEMORY_ADDRESS;
    size_t words = bl_len / 4U;

    for (size_t i = 0; i < words; i++, addr += 4U) {
        uint32_t w = rd_le32(&bl[i * 4U]);
        int rc = hif_reg_write32(HIF_SRAM_BASE_ADDR_REG_ID, addr);
        if (rc != 0) return rc;
        rc = hif_reg_write32(HIF_AHB_DPORT_REG_ID, w);
        if (rc != 0) return rc;
    }
    return 0;
}

static int xr819_download_firmware(const uint8_t *fw, size_t fw_len)
{
    uint32_t val32 = 0U;
    uint32_t put = 0U, get = 0U;
    uint8_t *blk = (uint8_t *)malloc(DOWNLOAD_BLOCK_SIZE);
    if (!blk) {
        return -1;
    }

    int rc = hif_apb_write32(APB_ADDR(DOWNLOAD_IMAGE_SIZE_REG), DOWNLOAD_ARE_YOU_HERE);
    if (rc == 0) rc = hif_apb_write32(APB_ADDR(DOWNLOAD_PUT_REG), 0U);
    if (rc == 0) rc = hif_apb_write32(APB_ADDR(DOWNLOAD_GET_REG), 0U);
    if (rc == 0) rc = hif_apb_write32(APB_ADDR(DOWNLOAD_STATUS_REG), DOWNLOAD_PENDING);
    if (rc == 0) rc = hif_apb_write32(APB_ADDR(DOWNLOAD_FLAGS_REG), 0U);
    if (rc != 0) goto out;

    /* Release XR819 CPU reset & enable clock */
    rc = hif_reg_read32(HIF_CONFIG_REG_ID, &val32);
    if (rc != 0) goto out;
    val32 &= ~HIF_CONFIG_CPU_RESET_BIT;
    rc = hif_reg_write32(HIF_CONFIG_REG_ID, val32);
    if (rc != 0) goto out;
    val32 &= ~HIF_CONFIG_CPU_CLK_DIS_BIT;
    rc = hif_reg_write32(HIF_CONFIG_REG_ID, val32);
    if (rc != 0) goto out;

    /* Wait for bootloader handshake DOWNLOAD_I_AM_HERE */
    for (int i = 0; i < 100; i++) {
        rc = hif_apb_read32(APB_ADDR(DOWNLOAD_IMAGE_SIZE_REG), &val32);
        if (rc != 0) goto out;
        if (val32 == DOWNLOAD_I_AM_HERE) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (val32 != DOWNLOAD_I_AM_HERE) {
        printf("[xr819] bootloader handshake timeout (reg=0x%08lx)\n", (unsigned long)val32);
        rc = -20;
        goto out;
    }

    /* Announce total firmware image size */
    rc = hif_apb_write32(APB_ADDR(DOWNLOAD_IMAGE_SIZE_REG), (uint32_t)fw_len);
    if (rc != 0) goto out;

    /* Stream 1024-byte blocks into 32 KiB SRAM ring FIFO */
    uint32_t num_blocks = (uint32_t)((fw_len + DOWNLOAD_BLOCK_SIZE - 1U) / DOWNLOAD_BLOCK_SIZE);
    for (uint32_t b = 0; b < num_blocks; b++) {
        rc = hif_apb_read32(APB_ADDR(DOWNLOAD_STATUS_REG), &val32);
        if (rc != 0) goto out;
        if (val32 != DOWNLOAD_PENDING) {
            printf("[xr819] bootloader error status=0x%08lx at block %lu\n",
                   (unsigned long)val32, (unsigned long)b);
            rc = -21;
            goto out;
        }

        for (int i = 0; i < 100; i++) {
            rc = hif_apb_read32(APB_ADDR(DOWNLOAD_GET_REG), &get);
            if (rc != 0) goto out;
            if ((put - get) <= (DOWNLOAD_FIFO_SIZE - DOWNLOAD_BLOCK_SIZE)) break;
            vTaskDelay(pdMS_TO_TICKS((uint32_t)(i > 0 ? i : 1)));
        }
        if ((put - get) > (DOWNLOAD_FIFO_SIZE - DOWNLOAD_BLOCK_SIZE)) {
            printf("[xr819] firmware FIFO stall (put=%lu get=%lu)\n",
                   (unsigned long)put, (unsigned long)get);
            rc = -22;
            goto out;
        }

        size_t chunk = fw_len - put;
        if (chunk > DOWNLOAD_BLOCK_SIZE) chunk = DOWNLOAD_BLOCK_SIZE;
        memcpy(blk, fw + put, chunk);
        if (chunk < DOWNLOAD_BLOCK_SIZE) {
            memset(blk + chunk, 0, DOWNLOAD_BLOCK_SIZE - chunk);
        }

        uint32_t dst_addr = APB_ADDR(DOWNLOAD_FIFO_OFFSET + (put & (DOWNLOAD_FIFO_SIZE - 1U)));
        rc = hif_apb_write(dst_addr, blk, DOWNLOAD_BLOCK_SIZE);
        if (rc != 0) goto out;

        put += (uint32_t)chunk;
        rc = hif_apb_write32(APB_ADDR(DOWNLOAD_PUT_REG), put);
        if (rc != 0) goto out;
    }

    /* Wait for firmware checksum/boot completion */
    for (int i = 0; i < 300; i += 1 + i / 2) {
        rc = hif_apb_read32(APB_ADDR(DOWNLOAD_STATUS_REG), &val32);
        if (rc != 0) goto out;
        if (val32 != DOWNLOAD_PENDING) break;
        vTaskDelay(pdMS_TO_TICKS((uint32_t)(i > 0 ? i : 1)));
    }
    if (val32 != DOWNLOAD_SUCCESS) {
        printf("[xr819] firmware load completion failed (status=0x%08lx)\n", (unsigned long)val32);
        rc = -23;
        goto out;
    }
    rc = 0;

out:
    free(blk);
    return rc;
}

/* ---------- WSM RX dispatch & BH task (priority 5) ---------- */

static void xr819_wirq_isr_cb(void *arg)
{
    (void)arg;
    if (s_bh_sem) {
        BaseType_t woken = pdFALSE;
        xSemaphoreGiveFromISR(s_bh_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static void xr819_wake_bh(void)
{
    if (s_bh_sem) {
        (void)xSemaphoreGive(s_bh_sem);
    }
}

static void log_tx_confirm_entry(const uint8_t *e, uint32_t seq_idx)
{
    static uint32_t s_err_logs = 0;
    uint32_t pkt_id = rd_le32(e + 0U);
    uint32_t status = rd_le32(e + 4U);
    uint8_t  tx_rate = e[8];
    uint8_t  ack_fail = e[9];
    uint16_t flags = rd_le16(e + 10U);
    uint32_t media_delay = rd_le32(e + 24U);
    uint32_t queue_delay = rd_le32(e + 28U);
    /* Only treat actual TX failures (status != 0) as anomalies; single-retry 802.11
     * ACKs (ack_fail > 0, status == 0) are normal on 2.4 GHz and flood UART during RTSPS. */
    bool is_anom = (status != 0U);
    if (is_anom) {
        s_caps.tx_failures++;
    }

    if (seq_idx <= 16U || (is_anom && s_err_logs < 128U)) {
        if (is_anom) {
            s_err_logs++;
        }
        printf("[xr819] TX_CFM #%lu id=%lu st=%lu rate=%u ack_fail=%u flags=0x%04x delay=%lu/%lu\n",
               (unsigned long)seq_idx, (unsigned long)pkt_id, (unsigned long)status,
               (unsigned)tx_rate, (unsigned)ack_fail, (unsigned)flags,
               (unsigned long)media_delay, (unsigned long)queue_delay);
    }
}

static void wsm_handle_rx_frame(const uint8_t *buf, size_t wsm_len)
{
    if (wsm_len < 4U) return;
    uint16_t raw_id = rd_le16(buf + 2U);
    uint16_t wsm_id = raw_id & 0x0FFFU;
    uint8_t  if_id  = (uint8_t)((wsm_id >> 6) & 0x0FU);
    uint16_t base_id = (uint16_t)(wsm_id & ~0x03C0U);
    const uint8_t *p = buf + 4U;
    size_t plen = wsm_len - 4U;

    /* Every 0x04xx confirm releases 1 HW input buffer (multi-tx-confirm releases count-1 extra) */
    if (base_id & 0x0400U) {
        if (s_hw_bufs_used > 0) s_hw_bufs_used--;
    }

    if (base_id == 0x0800U) {
        uint32_t reason = (plen >= 4U) ? rd_le32(p) : 0xFFFFFFFFUL;
        printf("[xr819] FW EXCEPTION! reason=0x%08lx len=%u\n",
               (unsigned long)reason, (unsigned)plen);
        s_caps.bh_errors++;
        return;
    }

    if (base_id == 0x0801U) {
        /* WSM Startup Indication */
        if (plen >= 20U + 128U) {
            s_caps.num_inp_ch_bufs = rd_le16(p + 0U);
            s_caps.size_inp_ch_buf = rd_le16(p + 2U);
            s_caps.hw_id           = rd_le16(p + 4U);
            s_caps.hw_sub_id       = rd_le16(p + 6U);
            uint16_t st            = rd_le16(p + 8U);
            s_caps.fw_cap          = rd_le16(p + 10U);
            s_caps.fw_type         = rd_le16(p + 12U);
            s_caps.fw_api_ver      = rd_le16(p + 14U);
            s_caps.fw_build        = rd_le16(p + 16U);
            s_caps.fw_ver          = rd_le16(p + 18U);
            memcpy(s_caps.fw_label, p + 20U, 128U);
            s_caps.fw_label[128] = '\0';
            if (st == 0U) {
                s_caps.ready = true;
                printf("[xr819] FW ready: bufs=%ux%u hw=%u.%u ver=%u.%u api=%u label=\"%s\"\n",
                       (unsigned)s_caps.num_inp_ch_bufs, (unsigned)s_caps.size_inp_ch_buf,
                       (unsigned)s_caps.hw_id, (unsigned)s_caps.hw_sub_id,
                       (unsigned)s_caps.fw_ver, (unsigned)s_caps.fw_build,
                       (unsigned)s_caps.fw_api_ver, s_caps.fw_label);
                if (s_startup_sem) {
                    (void)xSemaphoreGive(s_startup_sem);
                }
            }
        }
        return;
    }

    if (base_id == 0x0404U) {
        /* Single TX confirm (32-byte XR819 wsm_tx_confirm incl. rate_try[3]) */
        s_caps.tx_confirms++;
        if (plen >= 32U) {
            log_tx_confirm_entry(p, s_caps.tx_confirms);
        } else {
            printf("[xr819] TX_CFM short plen=%u\n", (unsigned)plen);
        }
        return;
    }

    if (base_id == 0x041EU) {
        /* Multi-TX confirm: u32 count + count * 32-byte wsm_tx_confirm */
        if (plen >= 4U) {
            uint32_t cnt = rd_le32(p);
            if (cnt > 1U) {
                int extra = (int)(cnt - 1U);
                s_hw_bufs_used = (s_hw_bufs_used > extra) ? (s_hw_bufs_used - extra) : 0;
            }
            for (uint32_t i = 0; i < cnt; i++) {
                s_caps.tx_confirms++;
                if (4U + (size_t)(i + 1U) * 32U <= plen) {
                    log_tx_confirm_entry(p + 4U + (size_t)i * 32U, s_caps.tx_confirms);
                }
            }
        }
        return;
    }

    if (base_id & 0x0400U) {
        /* Synchronous command confirm */
        uint32_t st = (plen >= 4U) ? rd_le32(p) : 1U;
        if ((base_id & ~0x0400U) == s_cmd_expect_id) {
            s_cmd_status = (st == 0U) ? 0 : -(int)st;
            s_cmd_expect_id = 0xFFFFU;
            if (s_cmd_done_sem) {
                (void)xSemaphoreGive(s_cmd_done_sem);
            }
        }
        return;
    }

    if (base_id == 0x0804U) {
        /* Receive Indication (12-byte WSM RX header + 802.11 frame) */
        if (plen >= 12U) {
            xr819_rx_meta_t meta;
            meta.status  = rd_le32(p + 0U);
            meta.channel = rd_le16(p + 4U);
            meta.rx_rate = p[6];
            uint8_t rcpi = p[7];
            meta.rssi_dbm = (int8_t)((int)rcpi / 2 - 110);
            meta.flags   = rd_le32(p + 8U);
            meta.if_id   = if_id;
            s_caps.rx_frames++;
            if (s_rx_cb) {
                s_rx_cb(&meta, p + 12U, plen - 12U, s_cb_ctx);
            }
        }
        return;
    }

    if (base_id == 0x0806U) {
        /* Scan Complete Indication */
        if (plen >= 6U && s_scan_cb) {
            uint32_t st = rd_le32(p + 0U);
            uint8_t nch = p[5];
            s_scan_cb(st, nch, s_cb_ctx);
        }
        return;
    }

    if (base_id == 0x0805U) {
        /* WSM Event Indication */
        if (plen >= 8U && s_event_cb) {
            s_event_cb(rd_le32(p + 0U), rd_le32(p + 4U), s_cb_ctx);
        }
        return;
    }
}

static int bh_do_rx_one(uint16_t *next_len_io)
{
    uint16_t read_len = *next_len_io;
    if (read_len == 0U) {
        uint16_t ctrl = 0U;
        if (hif_reg_read16(HIF_CONTROL_REG_ID, &ctrl) != 0) {
            return -1;
        }
        read_len = (uint16_t)((ctrl & HIF_CTRL_NEXT_LEN_MASK) << 1);
    }
    if (read_len == 0U) {
        return 0;
    }
    if (read_len < 4U || (size_t)read_len + 2U > WSM_RX_BUF_MAX) {
        *next_len_io = 0U;
        return -2;
    }

    /* Include 2-byte piggyback control register trailer */
    size_t want_len = (size_t)read_len + 2U;
    size_t aligned_len = bsp_sdio_align_len(want_len);
    if (aligned_len > WSM_RX_BUF_MAX) {
        *next_len_io = 0U;
        return -3;
    }

    if (hif_data_read(s_rx_buf, aligned_len) != 0) {
        *next_len_io = 0U;
        return -4;
    }

    /* Extract piggybacked next-message length from last 16-bit word */
    uint16_t piggy = rd_le16(&s_rx_buf[aligned_len - 2U]);
    *next_len_io = (uint16_t)((piggy & HIF_CTRL_NEXT_LEN_MASK) << 1);

    uint16_t wsm_len = rd_le16(s_rx_buf);
    if (wsm_len >= 4U && wsm_len <= read_len) {
        wsm_handle_rx_frame(s_rx_buf, wsm_len);
    }
    return 1;
}

static int bh_do_tx_one(void)
{
    int max_bufs = s_caps.num_inp_ch_bufs ? (int)s_caps.num_inp_ch_bufs : 1;
    if (s_hw_bufs_used >= max_bufs) {
        return 0;
    }

    uint8_t *tx_ptr = NULL;
    size_t tx_len = 0U;
    tx_slot_t *slot = NULL;

    if (s_cmd_pending) {
        tx_ptr = s_cmd_buf;
        tx_len = s_cmd_len;
        s_cmd_pending = false;
    } else if (s_tx_q && xQueueReceive(s_tx_q, &slot, 0) == pdTRUE && slot != NULL) {
        tx_ptr = slot->buf;
        tx_len = slot->len;
    } else {
        return 0;
    }

    /* Stamp WSM TX sequence bits [15:13] */
    uint16_t id = rd_le16(tx_ptr + 2U);
    id = (uint16_t)((id & ~(WSM_TX_SEQ_MAX << 13)) | (((uint16_t)s_wsm_tx_seq & WSM_TX_SEQ_MAX) << 13));
    wr_le16(tx_ptr + 2U, id);

    size_t send_len = (tx_len <= 8U) ? 16U : tx_len;
    send_len = bsp_sdio_align_len(send_len);
    size_t buf_cap = slot ? WSM_TX_SLOT_SIZE : WSM_CMD_BUF_MAX;
    size_t hw_cap = s_caps.size_inp_ch_buf ? (size_t)s_caps.size_inp_ch_buf : buf_cap;
    if (send_len > buf_cap || send_len > hw_cap) {
        printf("[xr819] TX drop oversize: tx_len=%u aligned=%u buf_cap=%u hw_cap=%u\n",
               (unsigned)tx_len, (unsigned)send_len, (unsigned)buf_cap, (unsigned)hw_cap);
        if (slot) {
            free(slot);
        } else {
            s_cmd_status = -5;
            s_cmd_expect_id = 0xFFFFU;
            if (s_cmd_done_sem) {
                (void)xSemaphoreGive(s_cmd_done_sem);
            }
        }
        s_caps.bh_errors++;
        return -1;
    }
    if (send_len > tx_len) {
        memset(tx_ptr + tx_len, 0, send_len - tx_len);
    }

    s_hw_bufs_used++;
    int rc = hif_data_write(tx_ptr, send_len);
    if (slot) {
        free(slot);
    }
    if (rc != 0) {
        if (s_hw_bufs_used > 0) s_hw_bufs_used--;
        s_caps.bh_errors++;
        return -1;
    }
    s_wsm_tx_seq = (uint8_t)((s_wsm_tx_seq + 1U) & WSM_TX_SEQ_MAX);
    s_caps.tx_frames++;
    return 1;
}

static void xr819_bh_task(void *arg)
{
    (void)arg;
    uint16_t next_len = 0U;

    for (;;) {
        /* 5ms fallback once ready minimizes PE3 missed-edge jitter during RTSPS streaming;
         * keep 30ms before FW startup completes. */
        uint32_t wait_ms = s_caps.ready ? 5U : 30U;
        (void)xSemaphoreTake(s_bh_sem, pdMS_TO_TICKS(wait_ms));
        if (s_bh_stop) {
            break;
        }

        for (;;) {
            int txd = bh_do_tx_one();
            int rxd = 0;
            int rx_burst = 0;
            do {
                rxd = bh_do_rx_one(&next_len);
                if (rxd <= 0) {
                    break;
                }
                rx_burst++;
            } while (next_len != 0U && rx_burst < 16 && !s_bh_stop);
            if (txd < 0 || rxd < 0) {
                s_caps.bh_errors++;
                next_len = 0U;
                break;
            }
            if (txd == 0 && rx_burst == 0) {
                break;
            }
        }
    }
    s_bh_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- Synchronous WSM command sender ---------- */

static int wsm_send_cmd_sync(uint16_t cmd_id, uint8_t if_id,
                             const uint8_t *payload, size_t payload_len,
                             uint32_t timeout_ms)
{
    if (!s_caps.ready) {
        return -1;
    }
    size_t total_sz = 4U + payload_len;
    size_t aligned_sz = bsp_sdio_align_len((total_sz <= 8U) ? 16U : total_sz);
    size_t hw_cap = s_caps.size_inp_ch_buf ? (size_t)s_caps.size_inp_ch_buf : WSM_CMD_BUF_MAX;
    if (aligned_sz > WSM_CMD_BUF_MAX || aligned_sz > hw_cap) {
        printf("[xr819] WSM cmd 0x%04x oversize: total=%u aligned=%u hw_cap=%u\n",
               (unsigned)cmd_id, (unsigned)total_sz, (unsigned)aligned_sz, (unsigned)hw_cap);
        return -1;
    }

    xSemaphoreTake(s_cmd_mtx, portMAX_DELAY);
    (void)xSemaphoreTake(s_cmd_done_sem, 0);

    uint16_t total_len = (uint16_t)total_sz;
    wr_le16(s_cmd_buf + 0U, total_len);
    wr_le16(s_cmd_buf + 2U, (uint16_t)(cmd_id | (((uint16_t)if_id & 0x0FU) << 6)));
    if (payload && payload_len > 0U) {
        memcpy(s_cmd_buf + 4U, payload, payload_len);
    }

    s_cmd_len = total_len;
    s_cmd_expect_id = (uint16_t)(cmd_id & ~0x03C0U);
    s_cmd_status = -99;
    s_cmd_pending = true;
    xr819_wake_bh();

    int rc = -2;
    if (xSemaphoreTake(s_cmd_done_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        rc = s_cmd_status;
    } else {
        s_caps.cmd_timeouts++;
        s_cmd_pending = false;
        s_cmd_expect_id = 0xFFFFU;
        printf("[xr819] WSM cmd 0x%04x timeout\n", (unsigned)cmd_id);
    }

    xSemaphoreGive(s_cmd_mtx);
    return rc;
}

/* ---------- Public WSM APIs ---------- */

int xr819_wsm_write_mib(uint16_t mib_id, const void *data, size_t len, uint8_t if_id)
{
    if (len + 4U > WSM_CMD_BUF_MAX - 4U) {
        return -1;
    }
    uint8_t *tmp = (uint8_t *)malloc(4U + len);
    if (!tmp) return -1;
    wr_le16(tmp + 0U, mib_id);
    wr_le16(tmp + 2U, (uint16_t)len);
    if (data && len > 0U) {
        memcpy(tmp + 4U, data, len);
    }
    int rc = wsm_send_cmd_sync(0x0006U, if_id, tmp, 4U + len, 2000U);
    free(tmp);
    return rc;
}

int xr819_wsm_reset(bool reset_stats, uint8_t if_id)
{
    uint8_t p[4];
    wr_le32(p, reset_stats ? 0UL : 1UL);
    return wsm_send_cmd_sync(0x000AU, if_id, p, sizeof(p), 3000U);
}

int xr819_wsm_set_template_frame(uint8_t frame_type, uint8_t rate,
                                 const uint8_t *frame, size_t len, uint8_t if_id)
{
    if (!frame || len == 0U || len > 512U) return -1;
    uint8_t *buf = (uint8_t *)malloc(4U + len);
    if (!buf) return -1;
    buf[0] = frame_type;
    buf[1] = rate;
    wr_le16(buf + 2U, (uint16_t)len);
    memcpy(buf + 4U, frame, len);
    int rc = xr819_wsm_write_mib(XR819_MIB_TEMPLATE_FRAME, buf, 4U + len, if_id);
    free(buf);
    return rc;
}

int xr819_wsm_scan(const uint16_t *channels, uint8_t num_ch,
                   const char *ssid, size_t ssid_len, uint8_t if_id)
{
    if (!channels || num_ch == 0U || num_ch > 48U) return -1;
    uint8_t num_ssids = (ssid && ssid_len > 0U) ? 1U : 0U;
    if (ssid_len > 32U) ssid_len = 32U;

    size_t sz = 12U + (size_t)num_ch * 16U + (size_t)num_ssids * 36U;
    uint8_t *p = (uint8_t *)calloc(1, sz);
    if (!p) return -1;

    p[0] = XR819_BAND_2_4G;
    p[1] = 0U; /* WSM_SCAN_TYPE_FOREGROUND */
    p[2] = 0U; /* scanFlags */
    p[3] = XR819_RATE_1M;
    wr_le32(p + 4U, 0UL); /* autoScanInterval */
    p[8]  = 2U;           /* numOfProbeRequests (active scan x2) */
    p[9]  = num_ch;
    p[10] = num_ssids;
    p[11] = 0U;           /* probeDelay */

    size_t off = 12U;
    for (uint8_t i = 0; i < num_ch; i++) {
        wr_le16(p + off + 0U, channels[i]);
        wr_le16(p + off + 2U, 0U);
        wr_le32(p + off + 4U, 30UL);  /* minChannelTime TU */
        wr_le32(p + off + 8U, 110UL); /* maxChannelTime TU (> 100 TU beacon interval) */
        wr_le32(p + off + 12U, 0UL);
        off += 16U;
    }
    if (num_ssids) {
        wr_le32(p + off, (uint32_t)ssid_len);
        memcpy(p + off + 4U, ssid, ssid_len);
    }

    int rc = wsm_send_cmd_sync(0x0007U, if_id, p, sz, 2000U);
    free(p);
    return rc;
}

int xr819_wsm_stop_scan(uint8_t if_id)
{
    return wsm_send_cmd_sync(0x0008U, if_id, NULL, 0U, 2000U);
}

int xr819_wsm_join(const xr819_wsm_join_t *arg, uint8_t if_id)
{
    if (!arg) return -1;
    uint8_t p[60];
    memset(p, 0, sizeof(p));

    p[0] = arg->mode;
    p[1] = arg->band;
    wr_le16(p + 2U, arg->channel);
    memcpy(p + 4U, arg->bssid, 6U);
    wr_le16(p + 10U, arg->atim_window);
    p[12] = arg->preamble_type;
    p[13] = arg->probe_for_join;
    p[14] = arg->dtim_period ? arg->dtim_period : 1U;
    p[15] = arg->flags;
    wr_le32(p + 16U, arg->ssid_len);
    memcpy(p + 20U, arg->ssid, 32U);
    wr_le32(p + 52U, arg->beacon_interval ? arg->beacon_interval : 100UL);
    wr_le32(p + 56U, arg->basic_rate_set ? arg->basic_rate_set : 7UL);

    return wsm_send_cmd_sync(0x000BU, if_id, p, sizeof(p), 7000U);
}

int xr819_wsm_set_bss_params(uint8_t beacon_lost_cnt, uint16_t aid,
                             uint32_t operational_rate_set, uint8_t if_id)
{
    uint8_t p[8];
    p[0] = 0U;
    p[1] = beacon_lost_cnt;
    wr_le16(p + 2U, aid);
    wr_le32(p + 4U, operational_rate_set);
    return wsm_send_cmd_sync(0x0011U, if_id, p, sizeof(p), 2000U);
}

int xr819_wsm_set_association_mode(uint8_t flags, uint8_t preamble_type,
                                   uint32_t basic_rate_set, uint8_t if_id)
{
    uint8_t p[8];
    p[0] = flags;
    p[1] = preamble_type;
    p[2] = 0U; /* greenfield */
    p[3] = 0U; /* mpduStartSpacing */
    wr_le32(p + 4U, basic_rate_set);
    return xr819_wsm_write_mib(XR819_MIB_SET_ASSOCIATION_MODE, p, sizeof(p), if_id);
}

int xr819_wsm_set_beacon_wakeup_period(uint8_t dtim_period, uint16_t listen_interval,
                                       uint8_t if_id)
{
    uint8_t p[4];
    p[0] = dtim_period;
    p[1] = 0U;
    wr_le16(p + 2U, listen_interval);
    return xr819_wsm_write_mib(XR819_MIB_BEACON_WAKEUP_PERIOD, p, sizeof(p), if_id);
}

int xr819_wsm_set_pm(uint8_t pm_mode, uint8_t if_id)
{
    uint8_t p[4] = { pm_mode, 0U, 0U, 0U };
    return wsm_send_cmd_sync(0x0010U, if_id, p, sizeof(p), 2000U);
}

int xr819_wsm_add_key(const xr819_wsm_add_key_t *key, uint8_t if_id)
{
    if (!key) return -1;
    return wsm_send_cmd_sync(0x000CU, if_id, (const uint8_t *)key, sizeof(*key), 2000U);
}

int xr819_wsm_remove_key(uint8_t entry_index, uint8_t if_id)
{
    uint8_t p[4] = { entry_index, 0U, 0U, 0U };
    return wsm_send_cmd_sync(0x000DU, if_id, p, sizeof(p), 2000U);
}

int xr819_wsm_configure_sta_defaults(uint8_t if_id)
{
    /* 1. Default EDCA params (VO, VI, BE, BK) */
    uint8_t edca[44];
    memset(edca, 0, sizeof(edca));
    /* cwMin: BK=15, BE=15, VI=7, VO=3 (order in wsm.c: params[3], [2], [1], [0]) */
    wr_le16(edca + 0U, 15U); wr_le16(edca + 2U, 15U); wr_le16(edca + 4U, 7U); wr_le16(edca + 6U, 3U);
    /* cwMax: BK=1023, BE=1023, VI=15, VO=7 */
    wr_le16(edca + 8U, 1023U); wr_le16(edca + 10U, 1023U); wr_le16(edca + 12U, 15U); wr_le16(edca + 14U, 7U);
    /* aifns: BK=7, BE=3, VI=2, VO=2 */
    edca[16] = 7U; edca[17] = 3U; edca[18] = 2U; edca[19] = 2U;
    /* txOpLimit (us) */
    wr_le16(edca + 20U, 0U); wr_le16(edca + 22U, 0U); wr_le16(edca + 24U, 3008U); wr_le16(edca + 26U, 1504U);
    /* maxReceiveLifetime */
    wr_le32(edca + 28U, 0xC8UL); wr_le32(edca + 32U, 0xC8UL); wr_le32(edca + 36U, 0xC8UL); wr_le32(edca + 40U, 0xC8UL);
    int rc_edca = wsm_send_cmd_sync(0x0013U, if_id, edca, sizeof(edca), 2000U);

    /* 2. TX rate retry policy #0 (smooth fallback: 54M->36M->24M->18M->12M->6M->11M->2M->1M) */
    uint8_t pol[24];
    memset(pol, 0, sizeof(pol));
    pol[0] = 1U;    /* numTxRatePolicies = 1 */
    pol[4] = 0U;    /* policyIndex = 0 */
    pol[5] = 15U;   /* shortRetryCount */
    pol[6] = 12U;   /* longRetryCount */
    pol[7] = 0x0CU; /* policyFlags: BIT(2) terminate retries | BIT(3) count initial tx */
    pol[8] = 0U;    /* rateRecoveryCount */
    /* rateCountIndices[0..2]: nibble per rate index (0..23), 2 retries on high rates, 4 on 1M */
    wr_le32(pol + 12U, 0x02002024UL); /* rates 0(1M):4, 1(2M):2, 3(11M):2, 6(6M):2 */
    wr_le32(pol + 16U, 0x00202222UL); /* rates 8(12M):2, 9(18M):2, 10(24M):2, 11(36M):2, 13(54M):2 */
    wr_le32(pol + 20U, 0x00000000UL);
    int rc_pol = xr819_wsm_write_mib(XR819_MIB_TX_RATE_RETRY_POLICY, pol, sizeof(pol), if_id);

    /* 3. Protected management policy: unprotected mgmt allowed */
    uint32_t mgmt_pol = (1UL << 1) | (1UL << 2);
    int rc_mgmt = xr819_wsm_write_mib(XR819_MIB_PROTECTED_MGMT_POLICY, &mgmt_pol, 4U, if_id);

    /* 4. Block ACK policy: disabled for simplicity on single-core RTOS */
    uint8_t ba[4] = { 0U, 0U, 0U, 0U };
    int rc_ba = xr819_wsm_write_mib(XR819_MIB_BLOCK_ACK_POLICY, ba, sizeof(ba), if_id);

    /* 5. Operational PM: active mode (never sleep) + disableMoreFlagUsage */
    uint32_t op_pm = (1UL << 4);
    int rc_pm = xr819_wsm_write_mib(XR819_MIB_OPERATIONAL_PM, &op_pm, 4U, if_id);

    /* 6. Disable beacon filter so beacons & mgmt pass cleanly */
    uint32_t bcn_flt[2] = { 0UL, 0UL };
    int rc_bcn = xr819_wsm_write_mib(XR819_MIB_BEACON_FILTER_ENABLE, bcn_flt, sizeof(bcn_flt), if_id);

    /* 7. RX filter, BSSID filter & TX power (restore 20.0 dBm after wsm_reset) */
    uint32_t rx_flt = 0UL;
    int rc_rxf = xr819_wsm_write_mib(XR819_MIB_RX_FILTER, &rx_flt, sizeof(rx_flt), if_id);
    uint8_t bssid_flt[4] = { 0U, 0U, 0U, 0U }; /* filter=0 => BSSID filtering enabled */
    int rc_bssidf = xr819_wsm_write_mib(XR819_MIB_DISABLE_BSSID_FILTER, bssid_flt, sizeof(bssid_flt), if_id);
    uint32_t tx_pwr = 200UL; /* 20.0 dBm (unit: 0.1 dBm) */
    int rc_pwr = xr819_wsm_write_mib(XR819_MIB_DOT11_TX_POWER, &tx_pwr, sizeof(tx_pwr), if_id);

    if (rc_edca || rc_pol || rc_mgmt || rc_ba || rc_pm || rc_bcn || rc_rxf || rc_bssidf || rc_pwr) {
        printf("[xr819] sta_defaults err: edca=%d pol=%d mgmt=%d ba=%d pm=%d bcn=%d rxf=%d bssidf=%d pwr=%d\n",
               rc_edca, rc_pol, rc_mgmt, rc_ba, rc_pm, rc_bcn, rc_rxf, rc_bssidf, rc_pwr);
    }

    return 0;
}

int xr819_wsm_tx_80211(const uint8_t *frame, size_t len,
                       uint8_t rate_id, uint8_t policy_idx, uint8_t if_id)
{
    if (!s_caps.ready || !frame || len == 0U) {
        return -1;
    }
    size_t total_sz = sizeof(wsm_tx_hdr_t) + len;
    size_t aligned_sz = bsp_sdio_align_len((total_sz <= 8U) ? 16U : total_sz);
    size_t hw_cap = s_caps.size_inp_ch_buf ? (size_t)s_caps.size_inp_ch_buf : WSM_TX_SLOT_SIZE;
    if (aligned_sz > WSM_TX_SLOT_SIZE || aligned_sz > hw_cap) {
        printf("[xr819] TX 802.11 oversize: len=%u total=%u aligned=%u hw_cap=%u\n",
               (unsigned)len, (unsigned)total_sz, (unsigned)aligned_sz, (unsigned)hw_cap);
        return -1;
    }

    tx_slot_t *slot = (tx_slot_t *)malloc(sizeof(tx_slot_t));
    if (!slot) {
        return -2;
    }

    uint16_t total = (uint16_t)total_sz;
    wsm_tx_hdr_t *w = (wsm_tx_hdr_t *)slot->buf;
    memset(w, 0, sizeof(*w));
    w->hdr.len       = total;
    w->hdr.id        = (uint16_t)(0x0004U | (((uint16_t)if_id & 0x0FU) << 6));
    w->packet_id     = s_packet_id_seq++;
    w->max_tx_rate   = rate_id;
    w->queue_id      = 0U; /* Best effort, raw_link_id=0 */
    w->more          = 0U;
    w->flags         = (uint8_t)((policy_idx & 0x07U) << 4);
    w->reserved      = 0U;
    w->expire_time   = 0U;
    w->ht_tx_params  = 0U;

    memcpy(slot->buf + sizeof(wsm_tx_hdr_t), frame, len);
    slot->len = total;

    if (xQueueSend(s_tx_q, &slot, pdMS_TO_TICKS(100)) != pdTRUE) {
        free(slot);
        return -3;
    }
    xr819_wake_bh();
    return 0;
}

/* ---------- HIF Initialization & Teardown ---------- */

static int xr819_hif_init_impl(const uint8_t mac_addr[6])
{
    if (s_caps.ready) {
        return 0;
    }

    if (mac_addr) {
        memcpy(s_mac_addr, mac_addr, 6U);
    }

    const romfs_entry_t *bl_blob  = romfs_assets_find("/lib/firmware/xr819/boot_xr819.bin");
    const romfs_entry_t *fw_blob  = romfs_assets_find("/lib/firmware/xr819/fw_xr819.bin");
    const romfs_entry_t *sdd_blob = romfs_assets_find("/lib/firmware/xr819/sdd_xr819.bin");
    if (!bl_blob || !fw_blob || !sdd_blob) {
        printf("[xr819] missing embedded firmware blobs in RomFS\n");
        return -1;
    }

    if (!s_bh_sem)      s_bh_sem      = xSemaphoreCreateBinary();
    if (!s_startup_sem) s_startup_sem = xSemaphoreCreateBinary();
    if (!s_cmd_mtx)     s_cmd_mtx     = xSemaphoreCreateMutex();
    if (!s_cmd_done_sem) s_cmd_done_sem = xSemaphoreCreateBinary();
    if (!s_tx_q)        s_tx_q        = xQueueCreate(WSM_TX_QUEUE_DEPTH, sizeof(tx_slot_t *));

    memset(&s_caps, 0, sizeof(s_caps));
    s_buf_id_rx = 0;
    s_buf_id_tx = 0;
    s_wsm_tx_seq = 0;
    s_hw_bufs_used = 0;
    s_bh_stop = false;
    (void)xSemaphoreTake(s_startup_sem, 0);

    /* Steps 1-5: Enumerate SDIO, program DPLL, wake WLAN, verify ACCESS_MODE and download FW.
     * Retry once with a full hard reset if a warm reboot left XR819 out of ACCESS_MODE. */
    uint32_t cfg = 0U;
    uint16_t ctrl = 0U;
    int rc = 0;
    for (int init_try = 0; init_try < 2; init_try++) {
        rc = bsp_sdio_init();
        if (rc != 0) {
            printf("[xr819] bsp_sdio_init failed (rc=%d, try=%d/2)\n", rc, init_try + 1);
            bsp_sdio_deinit();
            if (init_try == 0) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            return rc;
        }

        /* Step 2: Check XR819 HIF hardware signature in CONFIG register */
        cfg = 0U;
        rc = hif_reg_read32(HIF_CONFIG_REG_ID, &cfg);
        if (rc != 0) {
            printf("[xr819] failed to read HIF_CONFIG_REG (rc=%d, try=%d/2)\n", rc, init_try + 1);
            bsp_sdio_deinit();
            if (init_try == 0) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            return -2;
        }
        if (((cfg >> 24) & 0x4UL) != 0x4UL) {
            printf("[xr819] unexpected HIF_CONFIG=0x%08lx (not XR819)\n", (unsigned long)cfg);
            return -3;
        }

        /* Step 3: Parse SDD reference clock and program DPLL */
        uint32_t dpll = parse_sdd_dpll(sdd_blob->data, sdd_blob->size);
        s_caps.dpll_val = dpll;
        rc = hif_reg_write32(HIF_TSET_GEN_R_W_REG_ID, dpll);
        if (rc != 0) return -4;
        vTaskDelay(pdMS_TO_TICKS(5));
        uint32_t dpll_rb = 0U;
        rc = hif_reg_read32(HIF_TSET_GEN_R_W_REG_ID, &dpll_rb);
        if (rc != 0 || dpll_rb != dpll) {
            printf("[xr819] DPLL verify failed: wrote=0x%08lx read=0x%08lx\n",
                   (unsigned long)dpll, (unsigned long)dpll_rb);
            return -5;
        }

        /* Step 4: Wake up WLAN core via HIF_CTRL_WUP_BIT and poll HIF_CTRL_RDY_BIT */
        ctrl = 0U;
        rc = hif_reg_read16(HIF_CONTROL_REG_ID, &ctrl);
        if (rc != 0) return -6;
        rc = hif_reg_write16(HIF_CONTROL_REG_ID, (uint16_t)(ctrl | HIF_CTRL_WUP_BIT));
        if (rc != 0) return -6;

        for (int i = 0; i < 300; i += 1 + i / 2) {
            rc = hif_reg_read16(HIF_CONTROL_REG_ID, &ctrl);
            if (rc != 0) return -6;
            if (ctrl & HIF_CTRL_RDY_BIT) break;
            vTaskDelay(pdMS_TO_TICKS((uint32_t)(i > 0 ? i : 1)));
        }
        if (!(ctrl & HIF_CTRL_RDY_BIT)) {
            printf("[xr819] WLAN wakeup timeout (ctrl=0x%04x)\n", (unsigned)ctrl);
            return -7;
        }

        /* Step 5: Must be in direct ACCESS_MODE after clean reset before downloading FW */
        rc = hif_reg_read32(HIF_CONFIG_REG_ID, &cfg);
        if (rc != 0) return -8;
        if (!(cfg & HIF_CONFIG_ACCESS_MODE_BIT)) {
            printf("[xr819] chip not in ACCESS_MODE (cfg=0x%08lx, try=%d/2), forcing hard reset...\n",
                   (unsigned long)cfg, init_try + 1);
            bsp_sdio_deinit();
            vTaskDelay(pdMS_TO_TICKS(100));
            if (init_try == 0) {
                continue;
            }
            return -8;
        }

        /* Ensure XR819 CPU is held in reset before writing bootloader into SRAM */
        if (!(cfg & HIF_CONFIG_CPU_RESET_BIT)) {
            cfg |= HIF_CONFIG_CPU_RESET_BIT;
            (void)hif_reg_write32(HIF_CONFIG_REG_ID, cfg);
        }

        printf("[xr819] downloading boot (%u B) + fw (%u B) + sdd (%u B)...\n",
               (unsigned)bl_blob->size, (unsigned)fw_blob->size, (unsigned)sdd_blob->size);
        rc = xr819_download_bootloader(bl_blob->data, bl_blob->size);
        if (rc != 0) return -9;
        rc = xr819_download_firmware(fw_blob->data, fw_blob->size);
        if (rc != 0) return -10;
        break;
    }

    /* Step 6: Enable XRADIO IRQ+RDY in CONFIG, switch to Queue (Message) Mode,
     * and configure 64-byte block size BEFORE starting high-priority BH task / WIRQ
     * so BH can never race ahead and consume RX sequence #0 in direct access mode,
     * and full-MTU 1568B TX frames align to 1600B (<= 1632B HIF input buffer). */
    rc = hif_reg_read32(HIF_CONFIG_REG_ID, &cfg);
    if (rc != 0) return -12;
    cfg |= HIF_CONF_IRQ_RDY_ENABLE;
    rc = hif_reg_write32(HIF_CONFIG_REG_ID, cfg);
    if (rc != 0) return -12;

    cfg &= ~HIF_CONFIG_ACCESS_MODE_BIT;
    rc = hif_reg_write32(HIF_CONFIG_REG_ID, cfg);
    if (rc != 0) return -13;

    /* Per xradio fwio.c: must delay 10ms and read CONFIG to arm first IRQ */
    vTaskDelay(pdMS_TO_TICKS(10));
    (void)hif_reg_read32(HIF_CONFIG_REG_ID, &cfg);

    bsp_sdio_lock();
    (void)bsp_sdio_set_block_size(1U, 64U);
    bsp_sdio_unlock();

    /* Step 7: Start BH task (priority 5 > lwip_net prio 4 > UI) and arm PE3 WIRQ */
    if (!s_bh_task) {
        if (xTaskCreate(xr819_bh_task, "xr819_bh", 4096, NULL, 5, &s_bh_task) != pdPASS) {
            return -11;
        }
    }
    (void)bsp_sdio_enable_wirq(xr819_wirq_isr_cb, NULL);
    xr819_wake_bh();

    /* Step 8: Wait for WSM Startup Indication (0x0801) */
    if (xSemaphoreTake(s_startup_sem, pdMS_TO_TICKS(3000)) != pdTRUE || !s_caps.ready) {
        printf("[xr819] WSM startup indication timeout!\n");
        return -14;
    }

    /* Keep device awake */
    (void)hif_reg_write16(HIF_CONTROL_REG_ID, HIF_CTRL_WUP_BIT);
    (void)hif_reg_read16(HIF_CONTROL_REG_ID, &ctrl);

    /* Step 9: Post-startup WSM operational config (matches xradio main.c + sta.c) */
    uint32_t op_pm = (1UL << 4); /* Active mode + disableMoreFlagUsage */
    (void)xr819_wsm_write_mib(XR819_MIB_OPERATIONAL_PM, &op_pm, 4U, 0U);
    uint32_t multi_tx = 1UL;
    (void)xr819_wsm_write_mib(XR819_MIB_USE_MULTI_TX_CONF, &multi_tx, 4U, 0U);

    /* WSM_CONFIGURATION (0x0009) with SDD DPD block + station MAC */
    size_t cfg_sz = 12U + 12U + sdd_blob->size;
    uint8_t *cfg_buf = (uint8_t *)calloc(1, cfg_sz);
    if (!cfg_buf) return -15;
    wr_le32(cfg_buf + 0U, 0UL);
    wr_le32(cfg_buf + 4U, 0UL);
    wr_le32(cfg_buf + 8U, 0UL);
    wr_le16(cfg_buf + 12U, (uint16_t)(sdd_blob->size + 12U));
    wr_le16(cfg_buf + 14U, 1U); /* DPD version */
    memcpy(cfg_buf + 16U, s_mac_addr, 6U);
    wr_le16(cfg_buf + 22U, 5U); /* DPD flags */
    memcpy(cfg_buf + 24U, sdd_blob->data, sdd_blob->size);
    rc = wsm_send_cmd_sync(0x0009U, 0U, cfg_buf, cfg_sz, 3000U);
    free(cfg_buf);
    if (rc != 0) {
        printf("[xr819] wsm_configuration failed (rc=%d)\n", rc);
        return -16;
    }

    /* Set default TX output power to 20.0 dBm (WSM MIB unit is 0.1 dBm) */
    uint32_t pwr = 200UL;
    (void)xr819_wsm_write_mib(XR819_MIB_DOT11_TX_POWER, &pwr, 4U, 0U);
    (void)xr819_wsm_configure_sta_defaults(0U);

    return 0;
}

int xr819_hif_init(const uint8_t mac_addr[6])
{
    s_init_busy = true;
    int rc = xr819_hif_init_impl(mac_addr);
    s_init_busy = false;
    return rc;
}

void xr819_hif_deinit(void)
{
    s_caps.ready = false;
    s_bh_stop = true;
    xr819_wake_bh();
    for (int i = 0; i < 20 && s_bh_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (s_tx_q) {
        tx_slot_t *slot = NULL;
        while (xQueueReceive(s_tx_q, &slot, 0) == pdTRUE) {
            if (slot) {
                free(slot);
            }
        }
    }
    s_cmd_pending = false;
    s_cmd_expect_id = 0xFFFFU;
    s_hw_bufs_used = 0;
    bsp_sdio_deinit();
}

bool xr819_hif_is_ready(void)
{
    return s_caps.ready;
}

bool xr819_hif_is_busy(void)
{
    if (s_init_busy || s_cmd_pending || s_hw_bufs_used > 0) {
        return true;
    }
    if (s_tx_q && uxQueueMessagesWaiting(s_tx_q) > 0U) {
        return true;
    }
    return false;
}

void xr819_hif_get_caps(xr819_caps_t *out)
{
    if (out) {
        *out = s_caps;
    }
}

void xr819_hif_set_callbacks(xr819_rx_cb_t rx_cb,
                             xr819_scan_done_cb_t scan_cb,
                             xr819_event_cb_t event_cb,
                             void *ctx)
{
    s_rx_cb = rx_cb;
    s_scan_cb = scan_cb;
    s_event_cb = event_cb;
    s_cb_ctx = ctx;
}
