#include <stdio.h>
#include <string.h>
#include "bsp_cedrus.h"

#define ALIGN_UP(v, a) (((uint32_t)(v) + ((uint32_t)(a) - 1U)) & ~((uint32_t)(a) - 1U))
#define DIV_CEIL(n, d) (((uint32_t)(n) + (uint32_t)(d) - 1U) / (uint32_t)(d))

/* Pure SDROT opcode normalization & ST12 buffer geometry (host-testable) */
int bsp_cedrus_sdrot_normalize_op(uint32_t angle_deg, bool hflip, bool vflip, uint32_t *out_op)
{
    if (!out_op) {
        return -1;
    }
    if (angle_deg != 0U && angle_deg != 90U && angle_deg != 180U && angle_deg != 270U) {
        return -1;
    }
    /* Single-mirror + 90/270 -> op 6/7 (unverified on VE 0x1663 silicon, rejected) */
    if ((hflip != vflip) && (angle_deg == 90U || angle_deg == 270U)) {
        return -1;
    }

    if (hflip && vflip) {
        angle_deg = (angle_deg + 180U) % 360U;
        hflip = false;
        vflip = false;
    }
    if (hflip != vflip) {
        if (angle_deg == 180U) {
            hflip = !hflip;
            vflip = !vflip;
        }
        *out_op = hflip ? BSP_CEDRUS_SDROT_OP_HMIRROR : BSP_CEDRUS_SDROT_OP_VMIRROR;
    } else {
        *out_op = (angle_deg / 90U) & 0x3U;
    }
    return 0;
}

void bsp_cedrus_st12_layout(uint32_t width, uint32_t height,
                            uint32_t *out_stride, uint32_t *out_uv_offset,
                            uint32_t *out_sizeimage)
{
    uint32_t w = (width < 16U) ? 16U : ((width > 3840U) ? 3840U : width);
    uint32_t h = (height < 16U) ? 16U : ((height > 3840U) ? 3840U : height);
    w = ALIGN_UP(w, 16U);
    h = ALIGN_UP(h, 16U);
    uint32_t stride = ALIGN_UP(w, 32U);
    uint32_t uv_off = stride * ALIGN_UP(h, 32U);
    uint32_t size = uv_off + (stride * ALIGN_UP(h, 64U)) / 2U;

    if (out_stride) *out_stride = stride;
    if (out_uv_offset) *out_uv_offset = uv_off;
    if (out_sizeimage) *out_sizeimage = size;
}

#ifndef EPASS_HOST_TEST

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "bsp_dma_pool.h"
#include "bsp_intc.h"
#include "bsp_timer.h"
#include "suniv_regs.h"

/* CCU registers for Video Engine */
#define CCU_PLL_VE_CTRL         (SUNIV_CCU_BASE + 0x018)
#define CCU_BUS_CLK_GATING1     (SUNIV_CCU_BASE + 0x064)
#define CCU_DRAM_CLK_GATE       (SUNIV_CCU_BASE + 0x100)
#define CCU_VE_CLK              (SUNIV_CCU_BASE + 0x13C)
#define CCU_BUS_SOFT_RST1       (SUNIV_CCU_BASE + 0x2C4)

/* Top-level VE registers (SUNIV_VE_BASE = 0x01C0E000) */
#define VE_MODE                     0x000
#define VE_MODE_PIC_WIDTH_IS_4096   BIT(22)
#define VE_MODE_PIC_WIDTH_MORE_2048 BIT(21)
#define VE_MODE_DISABLED            (0x07UL << 0)
#define VE_MODE_DEC_MPEG            (0x00UL << 0)
#define VE_MODE_DEC_H264            (0x01UL << 0)

/* MPEG / SDROT engine registers (+0x100, VE 0x1663 RotateHw1663) */
#define VE_DEC_MPEG_CTRL            0x114
#define VE_DEC_MPEG_CTRL_ROTATE_SCALE_OUT_EN BIT(8)
#define VE_DEC_MPEG_CTRL_ROTATE_IRQ_EN       BIT(6)
#define VE_DEC_MPEG_CTRL_ERROR_IRQ_EN        BIT(4)
#define VE_DEC_MPEG_CTRL_FINISH_IRQ_EN       BIT(3)
#define VE_DEC_MPEG_TRIGGER         0x118
#define VE_DEC_MPEG_TRIGGER_HW_ROTATE        (0x0CUL << 0)
#define VE_DEC_MPEG_STATUS          0x11C
#define VE_DEC_MPEG_STATUS_ROTATE_SUCCESS    BIT(3)
#define VE_DEC_MPEG_STATUS_ERROR             BIT(1)
#define VE_DEC_MPEG_STATUS_ROTATE_CLEAR_MASK 0x0FUL
#define VE_DEC_MPEG_REC_LUMA        0x148
#define VE_DEC_MPEG_REC_CHROMA      0x14C
#define VE_DEC_MPEG_SDROT_SIZE      0x1B8
#define VE_DEC_MPEG_ROT_LUMA        0x1CC
#define VE_DEC_MPEG_ROT_CHROMA      0x1D0
#define VE_DEC_MPEG_SDROT_CTRL      0x1D4

#define VE_BUF_CTRL                 0x050
#define VE_BUF_CTRL_INTRAPRED_EXT_RAM (0x02UL << 2)
#define VE_BUF_CTRL_DBLK_EXT_RAM      (0x02UL << 0)
#define VE_DBLK_DRAM_BUF_ADDR       0x054
#define VE_INTRAPRED_DRAM_BUF_ADDR  0x058

#define VE_CHROMA_BUF_LEN           0x0E8
#define VE_SECONDARY_OUT_FMT_TILED_32_NV12 (0x00UL << 30)
#define VE_PRIMARY_OUT_FMT          0x0EC
#define VE_PRIMARY_OUT_FMT_TILED_32_NV12   (0x00UL << 4)

/* H.264 VE registers (+0x200) */
#define VE_H264_SPS                 0x200
#define VE_H264_SPS_MBS_ONLY        BIT(18)
#define VE_H264_SPS_MBAFF           BIT(17)
#define VE_H264_SPS_DIRECT_8X8      BIT(16)

#define VE_H264_PPS                 0x204
#define VE_H264_PPS_ENTROPY_CABAC   BIT(15)
#define VE_H264_PPS_WEIGHTED_PRED   BIT(4)
#define VE_H264_PPS_CONST_INTRA     BIT(1)
#define VE_H264_PPS_TRANSFORM_8X8   BIT(0)

#define VE_H264_SHS                 0x208
#define VE_H264_SHS_FIRST_SLICE     BIT(5)
#define VE_H264_SHS_FIELD_PIC       BIT(4)
#define VE_H264_SHS_BOTTOM_FIELD    BIT(3)
#define VE_H264_SHS_DIRECT_SPATIAL  BIT(2)

#define VE_H264_SHS2                0x20C
#define VE_H264_SHS2_NUM_REF_OVRD   BIT(12)

#define VE_H264_SHS_WP              0x210
#define VE_H264_SHS_QP              0x21C
#define VE_H264_SHS_QP_DEFAULT_SM   BIT(24)

#define VE_H264_CTRL                0x220
#define VE_H264_CTRL_VLD_DATA_REQ   BIT(2)
#define VE_H264_CTRL_DECODE_ERR     BIT(1)
#define VE_H264_CTRL_SLICE_DECODE   BIT(0)
#define VE_H264_CTRL_INT_MASK \
    (VE_H264_CTRL_SLICE_DECODE | VE_H264_CTRL_DECODE_ERR | VE_H264_CTRL_VLD_DATA_REQ)

#define VE_H264_TRIGGER_TYPE        0x224
#define VE_H264_TRIGGER_N_BITS(x)   (((uint32_t)(x) & 0x3FUL) << 8)
#define VE_H264_TRIGGER_AVC_DECODE  (8UL << 0)
#define VE_H264_TRIGGER_INIT_SWDEC  (7UL << 0)
#define VE_H264_TRIGGER_FLUSH_BITS  (3UL << 0)

#define VE_H264_STATUS              0x228
#define VE_H264_STATUS_VLD_BUSY     BIT(8)
#define VE_H264_STATUS_VLD_DATA_REQ BIT(2)
#define VE_H264_STATUS_DECODE_ERR   BIT(1)
#define VE_H264_STATUS_SLICE_DECODE BIT(0)
#define VE_H264_STATUS_INT_MASK     VE_H264_CTRL_INT_MASK

#define VE_H264_VLD_ADDR            0x230
#define VE_H264_VLD_ADDR_FIRST      BIT(30)
#define VE_H264_VLD_ADDR_LAST       BIT(29)
#define VE_H264_VLD_ADDR_VALID      BIT(28)
#define VE_H264_VLD_ADDR_VAL(x)     (((x) & 0x0FFFFFF0UL) | ((x) >> 28))

#define VE_H264_VLD_OFFSET          0x234
#define VE_H264_VLD_LEN             0x238
#define VE_H264_VLD_END             0x23C
#define VE_H264_SDROT_CTRL          0x240
#define VE_H264_SDROT_LUMA          0x244
#define VE_H264_SDROT_CHROMA        0x248
#define VE_H264_OUTPUT_FRAME_IDX    0x24C
#define VE_H264_EXTRA_BUFFER1       0x250
#define VE_H264_EXTRA_BUFFER2       0x254
#define VE_H264_ERROR_CASE          0x2B8
#define VE_AVC_SRAM_PORT_OFFSET     0x2E0
#define VE_AVC_SRAM_PORT_DATA       0x2E4

/* H.264 SRAM offsets (word offsets shifted << 2 when written to PORT_OFFSET) */
#define CEDRUS_SRAM_H264_PRED_WEIGHT_TABLE  0x000U
#define CEDRUS_SRAM_H264_FRAMEBUFFER_LIST   0x100U
#define CEDRUS_SRAM_H264_REF_LIST_0         0x190U
#define CEDRUS_SRAM_H264_REF_LIST_1         0x199U
#define CEDRUS_SRAM_H264_SCALING_LIST_8x8_0 0x200U
#define CEDRUS_SRAM_H264_SCALING_LIST_8x8_1 0x210U
#define CEDRUS_SRAM_H264_SCALING_LIST_4x4   0x220U

#define CEDRUS_H264_FRAME_NUM               18U
#define CEDRUS_NEIGHBOR_INFO_BUF_SIZE       (32U * 1024U)
#define CEDRUS_MIN_PIC_INFO_BUF_SIZE        (130U * 1024U)

#define CEDRUS_H264_PIC_TYPE_FRAME          0U
#define CEDRUS_H264_PIC_TYPE_FIELD          1U
#define CEDRUS_H264_PIC_TYPE_MBAFF          2U

typedef enum {
    VE_ACTIVE_NONE  = 0,
    VE_ACTIVE_H264  = 1,
    VE_ACTIVE_SDROT = 2,
} ve_active_mode_t;

typedef struct __attribute__((packed)) {
    uint32_t top_field_order_cnt;
    uint32_t bottom_field_order_cnt;
    uint32_t frame_info;
    uint32_t luma_ptr;
    uint32_t chroma_ptr;
    uint32_t mv_col_top_ptr;
    uint32_t mv_col_bot_ptr;
    uint32_t reserved;
} cedrus_h264_sram_ref_pic_t;

static bool s_ve_inited = false;
static uint32_t s_engine_select_bias = 0U;
static SemaphoreHandle_t s_ve_sem = NULL;
static StaticSemaphore_t s_ve_sem_buf;
static SemaphoreHandle_t s_ve_mutex = NULL;
static StaticSemaphore_t s_ve_mutex_buf;
static volatile ve_active_mode_t s_ve_active_mode = VE_ACTIVE_NONE;
static volatile uint32_t s_ve_irq_status = 0U;

static inline void ve_write(uint32_t reg, uint32_t val)
{
    REG32(SUNIV_VE_BASE + reg) = val;
}

static inline uint32_t ve_read(uint32_t reg)
{
    return REG32(SUNIV_VE_BASE + reg);
}

static void ve_reset_pulse(void)
{
    REG32(CCU_BUS_SOFT_RST1) &= ~BIT(0);
    bsp_udelay(10);
    REG32(CCU_BUS_SOFT_RST1) |= BIT(0);
    bsp_udelay(5);
}

static void ve_isr(uint32_t irq, void *arg)
{
    BaseType_t woken = pdFALSE;
    (void)irq;
    (void)arg;

    if (s_ve_active_mode == VE_ACTIVE_SDROT) {
        uint32_t st = ve_read(VE_DEC_MPEG_STATUS);
        if (st & (VE_DEC_MPEG_STATUS_ROTATE_SUCCESS | VE_DEC_MPEG_STATUS_ERROR)) {
            s_ve_irq_status = st;
            ve_write(VE_DEC_MPEG_CTRL,
                     ve_read(VE_DEC_MPEG_CTRL) & ~(VE_DEC_MPEG_CTRL_ROTATE_IRQ_EN |
                                                   VE_DEC_MPEG_CTRL_ERROR_IRQ_EN |
                                                   VE_DEC_MPEG_CTRL_FINISH_IRQ_EN));
            ve_write(VE_DEC_MPEG_STATUS, VE_DEC_MPEG_STATUS_ROTATE_CLEAR_MASK);
            if (s_ve_sem != NULL) {
                xSemaphoreGiveFromISR(s_ve_sem, &woken);
            }
        }
        portYIELD_FROM_ISR(woken);
        return;
    }

    uint32_t st = ve_read(VE_H264_STATUS);
    if (st & VE_H264_STATUS_INT_MASK) {
        s_ve_irq_status = st;
        ve_write(VE_H264_CTRL, ve_read(VE_H264_CTRL) & ~VE_H264_CTRL_INT_MASK);
        ve_write(VE_H264_STATUS, VE_H264_STATUS_INT_MASK);
        if (s_ve_sem != NULL) {
            xSemaphoreGiveFromISR(s_ve_sem, &woken);
        }
    }
    portYIELD_FROM_ISR(woken);
}

int bsp_cedrus_init(void)
{
    if (s_ve_inited) {
        return 0;
    }

    if (s_ve_sem == NULL) {
        s_ve_sem = xSemaphoreCreateBinaryStatic(&s_ve_sem_buf);
    }
    if (s_ve_mutex == NULL) {
        s_ve_mutex = xSemaphoreCreateMutexStatic(&s_ve_mutex_buf);
    }

    /* 1. Map SRAM C1 to Video Engine */
    REG32(SUNIV_SRAM_CTL_BASE + 0x00U) |= 0x7FFFFFFFUL;

    /* 2. Enable PLL_VE @ 297 MHz (BIT(24)=0 frac enabled, BIT(25)=1 -> 297 MHz) */
    REG32(CCU_PLL_VE_CTRL) = BIT(31) | BIT(25);
    for (uint32_t i = 0; i < 100000U; i++) {
        if (REG32(CCU_PLL_VE_CTRL) & BIT(28)) {
            break;
        }
    }

    /* 3. Un-gate DRAM/AHB/VE clocks and release VE reset */
    REG32(CCU_BUS_SOFT_RST1) &= ~BIT(0);
    bsp_udelay(10);
    REG32(CCU_DRAM_CLK_GATE) |= BIT(0);
    REG32(CCU_BUS_CLK_GATING1) |= BIT(0);
    REG32(CCU_VE_CLK) = BIT(31);
    REG32(CCU_BUS_SOFT_RST1) |= BIT(0);
    bsp_udelay(10);

    /* 4. Probe suniv engine_select_bias (0 vs BIT(3)) */
    s_engine_select_bias = 0U;
    ve_write(VE_MODE, VE_MODE_DEC_H264);
    ve_write(VE_H264_CTRL, VE_H264_CTRL_INT_MASK);
    if (ve_read(VE_H264_CTRL) != VE_H264_CTRL_INT_MASK) {
        ve_write(VE_MODE, VE_MODE_DEC_H264 | BIT(3));
        ve_write(VE_H264_CTRL, VE_H264_CTRL_INT_MASK);
        if (ve_read(VE_H264_CTRL) == VE_H264_CTRL_INT_MASK) {
            s_engine_select_bias = BIT(3);
        } else {
            printf("[cedrus] WARN: H.264 VE register window unresponsive\n");
        }
    }
    ve_write(VE_H264_CTRL, 0U);
    ve_write(VE_H264_STATUS, VE_H264_STATUS_INT_MASK);
    ve_write(VE_MODE, VE_MODE_DISABLED);

    /* 5. Register VE IRQ 34 */
    bsp_intc_register(SUNIV_IRQ_VE, ve_isr, NULL);
    bsp_intc_enable(SUNIV_IRQ_VE);

    s_ve_inited = true;
    printf("[cedrus] init ok (PLL_VE=0x%08lX bias=0x%lx SRAM=0x%08lX)\n",
           (unsigned long)REG32(CCU_PLL_VE_CTRL),
           (unsigned long)s_engine_select_bias,
           (unsigned long)REG32(SUNIV_SRAM_CTL_BASE));
    return 0;
}

int bsp_cedrus_session_open(bsp_cedrus_session_t *sess,
                            uint32_t width, uint32_t height,
                            uint32_t cap_count, uint32_t max_nal_size)
{
    if (!sess || width == 0U || height == 0U ||
        cap_count == 0U || cap_count > BSP_CEDRUS_MAX_CAP_BUFS) {
        return -1;
    }
    if (bsp_cedrus_init() != 0) {
        return -1;
    }

    memset(sess, 0, sizeof(*sess));
    sess->width = width;
    sess->height = height;
    sess->cap_width = ALIGN_UP(width, 32U);
    sess->cap_height = ALIGN_UP(height, 32U);
    sess->cap_stride = sess->cap_width;
    sess->cap_uv_offset = sess->cap_stride * sess->cap_height;
    sess->cap_sizeimage = sess->cap_uv_offset +
        (sess->cap_stride * ALIGN_UP(sess->cap_height, 64U)) / 2U;
    sess->cap_count = cap_count;

    if (max_nal_size < 64U * 1024U) {
        max_nal_size = 64U * 1024U;
    }
    sess->max_nal_size = ALIGN_UP(max_nal_size + 64U, 4096U);

    sess->src_buf = bsp_dma_pool_alloc(sess->max_nal_size, 4096U);
    if (!sess->src_buf) {
        goto fail;
    }

    size_t pic_info_sz = (width > 2048U) ? (CEDRUS_H264_FRAME_NUM * 0x4000U)
                                         : (CEDRUS_H264_FRAME_NUM * 0x1000U);
    pic_info_sz += height * 2U * 64U;
    if (pic_info_sz < CEDRUS_MIN_PIC_INFO_BUF_SIZE) {
        pic_info_sz = CEDRUS_MIN_PIC_INFO_BUF_SIZE;
    }
    sess->pic_info_size = pic_info_sz;
    sess->pic_info_buf = bsp_dma_pool_alloc(pic_info_sz, 4096U);
    sess->neighbor_info_buf = bsp_dma_pool_alloc(CEDRUS_NEIGHBOR_INFO_BUF_SIZE, 16384U);
    sess->deblk_buf = bsp_dma_pool_alloc(ALIGN_UP(width, 32U) * 12U, 4096U);
    sess->intra_pred_buf = bsp_dma_pool_alloc(ALIGN_UP(width, 64U) * 5U * 2U, 4096U);
    if (!sess->pic_info_buf || !sess->neighbor_info_buf ||
        !sess->deblk_buf || !sess->intra_pred_buf) {
        goto fail;
    }

    for (uint32_t i = 0; i < cap_count; i++) {
        sess->cap_bufs[i] = bsp_dma_pool_alloc(sess->cap_sizeimage, 4096U);
        if (!sess->cap_bufs[i]) {
            goto fail;
        }
        /* Initialize to black YUV (Y=0x10, UV=0x80) */
        memset(sess->cap_bufs[i], 0x10, sess->cap_uv_offset);
        memset((uint8_t *)sess->cap_bufs[i] + sess->cap_uv_offset, 0x80,
               sess->cap_sizeimage - sess->cap_uv_offset);
    }

    sess->active = true;
    return 0;

fail:
    printf("[cedrus] DMA pool OOM opening %lux%lu x%lu (used=%u/%u KiB)\n",
           (unsigned long)width, (unsigned long)height, (unsigned long)cap_count,
           (unsigned)(bsp_dma_pool_used() / 1024U),
           (unsigned)(bsp_dma_pool_total() / 1024U));
    bsp_cedrus_session_close(sess);
    return -1;
}

void bsp_cedrus_session_close(bsp_cedrus_session_t *sess)
{
    if (!sess) {
        return;
    }
    if (s_ve_inited) {
        ve_write(VE_H264_CTRL, 0U);
        ve_write(VE_MODE, VE_MODE_DISABLED);
    }
    for (uint32_t i = 0; i < BSP_CEDRUS_MAX_CAP_BUFS; i++) {
        bsp_dma_pool_free(sess->mv_col_bufs[i]);
        bsp_dma_pool_free(sess->cap_bufs[i]);
    }
    bsp_dma_pool_free(sess->intra_pred_buf);
    bsp_dma_pool_free(sess->deblk_buf);
    bsp_dma_pool_free(sess->neighbor_info_buf);
    bsp_dma_pool_free(sess->pic_info_buf);
    bsp_dma_pool_free(sess->src_buf);
    memset(sess, 0, sizeof(*sess));
}

static void cedrus_write_sram(uint32_t off, const void *data, size_t len)
{
    const uint32_t *buf = (const uint32_t *)data;
    size_t words = (len + 3U) / 4U;

    ve_write(VE_AVC_SRAM_PORT_OFFSET, off << 2);
    for (size_t i = 0; i < words; i++) {
        ve_write(VE_AVC_SRAM_PORT_DATA, buf[i]);
    }
}

static void cedrus_skip_bits(int num)
{
    int count = 0;
    while (count < num) {
        int tmp = num - count;
        if (tmp > 32) {
            tmp = 32;
        }
        ve_write(VE_H264_TRIGGER_TYPE,
                 VE_H264_TRIGGER_FLUSH_BITS | VE_H264_TRIGGER_N_BITS(tmp));
        for (uint32_t t = 0; t < 100000U; t++) {
            if (!(ve_read(VE_H264_STATUS) & VE_H264_STATUS_VLD_BUSY)) {
                break;
            }
        }
        count += tmp;
    }
}

static int find_slot_by_ts(const bsp_cedrus_session_t *sess, uint64_t ts)
{
    for (uint32_t i = 0; i < sess->cap_count; i++) {
        if (sess->cap_ts[i] == ts && ts != 0ULL) {
            return (int)i;
        }
    }
    return -1;
}

static inline uint32_t ve_dma_addr(const void *ptr)
{
    uintptr_t p = (uintptr_t)ptr;
    return (p >= 0x80000000UL) ? (uint32_t)(p - 0x80000000UL) : (uint32_t)p;
}

static void fill_ref_pic(const bsp_cedrus_session_t *sess, int slot,
                         int32_t top_poc, int32_t bot_poc,
                         cedrus_h264_sram_ref_pic_t *pic)
{
    uint32_t luma = ve_dma_addr(sess->cap_bufs[slot]);
    uint32_t chroma = luma + sess->cap_uv_offset;
    uint32_t mv_top = ve_dma_addr(sess->mv_col_bufs[slot]);
    uint32_t mv_bot = mv_top + (uint32_t)(sess->mv_col_sizes[slot] / 2U);

    pic->top_field_order_cnt = (uint32_t)top_poc;
    pic->bottom_field_order_cnt = (uint32_t)bot_poc;
    pic->frame_info = ((uint32_t)sess->cap_pic_type[slot]) << 8;
    pic->luma_ptr = luma;
    pic->chroma_ptr = chroma;
    pic->mv_col_top_ptr = mv_top;
    pic->mv_col_bot_ptr = mv_bot;
    pic->reserved = 0U;
}

static void write_ref_list(const bsp_cedrus_session_t *sess,
                           const struct h264_legacy_decode_params *decode,
                           const __u8 *ref_list, uint8_t num_ref, uint32_t sram_off)
{
    uint8_t sram_array[32];
    memset(sram_array, 0, sizeof(sram_array));

    for (uint8_t i = 0; i < num_ref && i < 32U; i++) {
        uint8_t dpb_idx = ref_list[i];
        if (dpb_idx >= 16U) {
            continue;
        }
        const struct h264_legacy_dpb_entry *dpb = &decode->dpb[dpb_idx];
        if (!(dpb->flags & V4L2_H264_DPB_ENTRY_FLAG_ACTIVE)) {
            continue;
        }
        int slot = find_slot_by_ts(sess, dpb->reference_ts);
        if (slot < 0) {
            continue;
        }
        /* Frame-only: bit 0 is bottom-field flag (0), bits [5:1] = slot position */
        sram_array[i] = (uint8_t)(slot << 1);
    }

    size_t sz = ALIGN_UP(num_ref, 4U);
    if (sz > sizeof(sram_array)) {
        sz = sizeof(sram_array);
    }
    if (sz > 0U) {
        cedrus_write_sram(sram_off, sram_array, sz);
    }
}

static void write_pred_weight_table(const struct h264_legacy_slice_params *slice)
{
    const struct h264_legacy_pred_weight_table *pw = &slice->pred_weight_table;
    ve_write(VE_H264_SHS_WP,
             ((pw->chroma_log2_weight_denom & 0x7U) << 4) |
             ((pw->luma_log2_weight_denom & 0x7U) << 0));

    ve_write(VE_AVC_SRAM_PORT_OFFSET, CEDRUS_SRAM_H264_PRED_WEIGHT_TABLE << 2);
    for (int i = 0; i < 2; i++) {
        const struct h264_legacy_weight_factors *wf = &pw->weight_factors[i];
        for (int j = 0; j < 32; j++) {
            uint32_t val = (((uint32_t)wf->luma_offset[j] & 0x1FFU) << 16) |
                           ((uint32_t)wf->luma_weight[j] & 0x1FFU);
            ve_write(VE_AVC_SRAM_PORT_DATA, val);
        }
        for (int j = 0; j < 32; j++) {
            for (int k = 0; k < 2; k++) {
                uint32_t val = (((uint32_t)wf->chroma_offset[j][k] & 0x1FFU) << 16) |
                               ((uint32_t)wf->chroma_weight[j][k] & 0x1FFU);
                ve_write(VE_AVC_SRAM_PORT_DATA, val);
            }
        }
    }
}

static int h264_decode_slice_locked(bsp_cedrus_session_t *sess,
                                    int cap_slot, uint64_t ts,
                                    const uint8_t *nal_data, uint32_t nal_size,
                                    const struct vdec_h264_ctrls *ctrls,
                                    bool is_first_slice)
{
    s_ve_active_mode = VE_ACTIVE_H264;
    if (!sess || !sess->active || cap_slot < 0 ||
        (uint32_t)cap_slot >= sess->cap_count || !nal_data ||
        nal_size == 0U || nal_size + 16U > sess->max_nal_size || !ctrls) {
        return -1;
    }

    const struct h264_legacy_sps *sps = &ctrls->sps;
    const struct h264_legacy_pps *pps = &ctrls->pps;
    const struct h264_legacy_slice_params *slice = &ctrls->slice_params;
    const struct h264_legacy_decode_params *decode = &ctrls->decode_params;

    /* Lazy-alloc MV col buffer for this capture slot */
    if (!sess->mv_col_bufs[cap_slot]) {
        uint32_t field_sz = DIV_CEIL(sess->width, 16U) * DIV_CEIL(sess->height, 16U) * 16U;
        if (!(sps->flags & V4L2_H264_SPS_FLAG_DIRECT_8X8_INFERENCE)) {
            field_sz *= 2U;
        }
        if (!(sps->flags & V4L2_H264_SPS_FLAG_FRAME_MBS_ONLY)) {
            field_sz *= 2U;
        }
        size_t total_mv = (size_t)field_sz * 2U;
        sess->mv_col_bufs[cap_slot] = bsp_dma_pool_alloc(total_mv, 4096U);
        if (!sess->mv_col_bufs[cap_slot]) {
            return -1;
        }
        sess->mv_col_sizes[cap_slot] = total_mv;
        memset(sess->mv_col_bufs[cap_slot], 0, total_mv);
    }

    /* Copy compressed NAL to non-cacheable DMA src buffer */
    memcpy(sess->src_buf, nal_data, nal_size);
    memset((uint8_t *)sess->src_buf + nal_size, 0, 16U);

    /* Ensure output picture type and timestamp */
    sess->cap_ts[cap_slot] = ts;
    if (slice->flags & H264_LEGACY_SLICE_FLAG_FIELD_PIC) {
        sess->cap_pic_type[cap_slot] = CEDRUS_H264_PIC_TYPE_FIELD;
    } else if (sps->flags & V4L2_H264_SPS_FLAG_MB_ADAPTIVE_FRAME_FIELD) {
        sess->cap_pic_type[cap_slot] = CEDRUS_H264_PIC_TYPE_MBAFF;
    } else {
        sess->cap_pic_type[cap_slot] = CEDRUS_H264_PIC_TYPE_FRAME;
    }

    /* 1. Enable VE in H.264 mode + suniv TILED_32_NV12 output */
    uint32_t mode = VE_MODE_DEC_H264 | s_engine_select_bias;
    if (sess->width == 4096U) {
        mode |= VE_MODE_PIC_WIDTH_IS_4096;
    }
    if (sess->width > 2048U) {
        mode |= VE_MODE_PIC_WIDTH_MORE_2048;
    }
    ve_write(VE_MODE, mode);
    ve_write(VE_PRIMARY_OUT_FMT, VE_PRIMARY_OUT_FMT_TILED_32_NV12);
    ve_write(VE_CHROMA_BUF_LEN, VE_SECONDARY_OUT_FMT_TILED_32_NV12);

    if (sess->sd_ctrl != 0U && sess->sd_dst_buf != NULL) {
        uint32_t sd_luma = ve_dma_addr(sess->sd_dst_buf);
        ve_write(VE_H264_SDROT_LUMA, sd_luma);
        ve_write(VE_H264_SDROT_CHROMA, sd_luma + sess->sd_dst_uv_off);
        ve_write(VE_H264_SDROT_CTRL, sess->sd_ctrl);
    } else {
        ve_write(VE_H264_SDROT_CTRL, 0U);
    }
    ve_write(VE_H264_EXTRA_BUFFER1, ve_dma_addr(sess->pic_info_buf));
    ve_write(VE_H264_EXTRA_BUFFER2, ve_dma_addr(sess->neighbor_info_buf));

    /* 2. Scaling lists */
    if (pps->flags & V4L2_H264_PPS_FLAG_PIC_SCALING_MATRIX_PRESENT) {
        cedrus_write_sram(CEDRUS_SRAM_H264_SCALING_LIST_8x8_0,
                          ctrls->scaling_matrix.scaling_list_8x8[0],
                          sizeof(ctrls->scaling_matrix.scaling_list_8x8[0]));
        cedrus_write_sram(CEDRUS_SRAM_H264_SCALING_LIST_8x8_1,
                          ctrls->scaling_matrix.scaling_list_8x8[1],
                          sizeof(ctrls->scaling_matrix.scaling_list_8x8[1]));
        cedrus_write_sram(CEDRUS_SRAM_H264_SCALING_LIST_4x4,
                          ctrls->scaling_matrix.scaling_list_4x4,
                          sizeof(ctrls->scaling_matrix.scaling_list_4x4));
    }

    /* 3. Framebuffer list SRAM (indexed by slot position 0..17) */
    cedrus_h264_sram_ref_pic_t pic_list[CEDRUS_H264_FRAME_NUM];
    memset(pic_list, 0, sizeof(pic_list));
    for (uint32_t i = 0; i < 16U; i++) {
        const struct h264_legacy_dpb_entry *dpb = &decode->dpb[i];
        if (!(dpb->flags & V4L2_H264_DPB_ENTRY_FLAG_VALID) ||
            !(dpb->flags & V4L2_H264_DPB_ENTRY_FLAG_ACTIVE)) {
            continue;
        }
        int rslot = find_slot_by_ts(sess, dpb->reference_ts);
        if (rslot >= 0 && rslot != cap_slot && sess->mv_col_bufs[rslot] != NULL) {
            fill_ref_pic(sess, rslot,
                         dpb->top_field_order_cnt,
                         dpb->bottom_field_order_cnt,
                         &pic_list[rslot]);
        }
    }
    fill_ref_pic(sess, cap_slot,
                 decode->top_field_order_cnt,
                 decode->bottom_field_order_cnt,
                 &pic_list[cap_slot]);
    cedrus_write_sram(CEDRUS_SRAM_H264_FRAMEBUFFER_LIST, pic_list, sizeof(pic_list));
    ve_write(VE_H264_OUTPUT_FRAME_IDX, (uint32_t)cap_slot);

    /* 4. Bitstream VLD setup + suniv mandatory external DBLK/INTRAPRED DRAM buffers */
    uint32_t src_bus = ve_dma_addr(sess->src_buf);
    ve_write(VE_H264_VLD_LEN, nal_size * 8U);
    ve_write(VE_H264_VLD_OFFSET, 0U);
    ve_write(VE_H264_VLD_END, src_bus + nal_size);
    ve_write(VE_H264_VLD_ADDR,
             VE_H264_VLD_ADDR_VAL(src_bus) |
             VE_H264_VLD_ADDR_FIRST | VE_H264_VLD_ADDR_VALID | VE_H264_VLD_ADDR_LAST);

    ve_write(VE_BUF_CTRL, VE_BUF_CTRL_INTRAPRED_EXT_RAM | VE_BUF_CTRL_DBLK_EXT_RAM);
    ve_write(VE_DBLK_DRAM_BUF_ADDR, ve_dma_addr(sess->deblk_buf));
    ve_write(VE_INTRAPRED_DRAM_BUF_ADDR, ve_dma_addr(sess->intra_pred_buf));

    /* Required by VE even in stateless/sw-parsed slice header mode */
    ve_write(VE_H264_TRIGGER_TYPE, VE_H264_TRIGGER_INIT_SWDEC);
    cedrus_skip_bits((int)slice->header_bit_size);

    /* 5. Prediction weight table & reference lists */
    bool need_wp = ((pps->flags & V4L2_H264_PPS_FLAG_WEIGHTED_PRED) &&
                    (slice->slice_type == V4L2_H264_SLICE_TYPE_P ||
                     slice->slice_type == V4L2_H264_SLICE_TYPE_SP)) ||
                   ((pps->weighted_bipred_idc == 1U) &&
                    (slice->slice_type == V4L2_H264_SLICE_TYPE_B));
    if (need_wp) {
        write_pred_weight_table(slice);
    }

    if (slice->slice_type == V4L2_H264_SLICE_TYPE_P ||
        slice->slice_type == V4L2_H264_SLICE_TYPE_SP ||
        slice->slice_type == V4L2_H264_SLICE_TYPE_B) {
        write_ref_list(sess, decode, slice->ref_pic_list0,
                       (uint8_t)(slice->num_ref_idx_l0_active_minus1 + 1U),
                       CEDRUS_SRAM_H264_REF_LIST_0);
    }
    if (slice->slice_type == V4L2_H264_SLICE_TYPE_B) {
        write_ref_list(sess, decode, slice->ref_pic_list1,
                       (uint8_t)(slice->num_ref_idx_l1_active_minus1 + 1U),
                       CEDRUS_SRAM_H264_REF_LIST_1);
    }

    /* 6. PPS, SPS, SHS, SHS2, SHS_QP */
    uint32_t reg = (((uint32_t)slice->num_ref_idx_l0_active_minus1 & 0x1FU) << 10) |
                   (((uint32_t)slice->num_ref_idx_l1_active_minus1 & 0x1FU) << 5) |
                   (((uint32_t)pps->weighted_bipred_idc & 0x3U) << 2);
    if (pps->flags & V4L2_H264_PPS_FLAG_ENTROPY_CODING_MODE) {
        reg |= VE_H264_PPS_ENTROPY_CABAC;
    }
    if (pps->flags & V4L2_H264_PPS_FLAG_WEIGHTED_PRED) {
        reg |= VE_H264_PPS_WEIGHTED_PRED;
    }
    if (pps->flags & V4L2_H264_PPS_FLAG_CONSTRAINED_INTRA_PRED) {
        reg |= VE_H264_PPS_CONST_INTRA;
    }
    if (pps->flags & V4L2_H264_PPS_FLAG_TRANSFORM_8X8_MODE) {
        reg |= VE_H264_PPS_TRANSFORM_8X8;
    }
    ve_write(VE_H264_PPS, reg);

    reg = (((uint32_t)sps->chroma_format_idc & 0x7U) << 19) |
          (((uint32_t)sps->pic_width_in_mbs_minus1 & 0xFFU) << 8) |
          ((uint32_t)sps->pic_height_in_map_units_minus1 & 0xFFU);
    if (sps->flags & V4L2_H264_SPS_FLAG_FRAME_MBS_ONLY) {
        reg |= VE_H264_SPS_MBS_ONLY;
    }
    if (sps->flags & V4L2_H264_SPS_FLAG_MB_ADAPTIVE_FRAME_FIELD) {
        reg |= VE_H264_SPS_MBAFF;
    }
    if (sps->flags & V4L2_H264_SPS_FLAG_DIRECT_8X8_INFERENCE) {
        reg |= VE_H264_SPS_DIRECT_8X8;
    }
    ve_write(VE_H264_SPS, reg);

    bool mbaff_pic = !(slice->flags & H264_LEGACY_SLICE_FLAG_FIELD_PIC) &&
                     (sps->flags & V4L2_H264_SPS_FLAG_MB_ADAPTIVE_FRAME_FIELD);
    uint32_t pic_width_in_mbs = (uint32_t)sps->pic_width_in_mbs_minus1 + 1U;
    reg = (((slice->first_mb_in_slice % pic_width_in_mbs) & 0xFFU) << 24) |
          ((((slice->first_mb_in_slice / pic_width_in_mbs) * (mbaff_pic ? 2U : 1U)) & 0xFFU) << 16) |
          (decode->nal_ref_idc ? BIT(12) : 0U) |
          (((uint32_t)slice->slice_type & 0xFU) << 8) |
          ((uint32_t)slice->cabac_init_idc & 0x3U);
    if (is_first_slice) {
        reg |= VE_H264_SHS_FIRST_SLICE;
    }
    if (slice->flags & H264_LEGACY_SLICE_FLAG_FIELD_PIC) {
        reg |= VE_H264_SHS_FIELD_PIC;
    }
    if (slice->flags & H264_LEGACY_SLICE_FLAG_BOTTOM_FIELD) {
        reg |= VE_H264_SHS_BOTTOM_FIELD;
    }
    if (slice->flags & H264_LEGACY_SLICE_FLAG_DIRECT_SPATIAL_MV_PRED) {
        reg |= VE_H264_SHS_DIRECT_SPATIAL;
    }
    ve_write(VE_H264_SHS, reg);

    reg = VE_H264_SHS2_NUM_REF_OVRD |
          (((uint32_t)slice->num_ref_idx_l0_active_minus1 & 0x1FU) << 24) |
          (((uint32_t)slice->num_ref_idx_l1_active_minus1 & 0x1FU) << 16) |
          (((uint32_t)slice->disable_deblocking_filter_idc & 0x3U) << 8) |
          (((uint32_t)slice->slice_alpha_c0_offset_div2 & 0xFU) << 4) |
          ((uint32_t)slice->slice_beta_offset_div2 & 0xFU);
    ve_write(VE_H264_SHS2, reg);

    reg = (((uint32_t)pps->second_chroma_qp_index_offset & 0x3FU) << 16) |
          (((uint32_t)pps->chroma_qp_index_offset & 0x3FU) << 8) |
          ((uint32_t)(pps->pic_init_qp_minus26 + 26 + slice->slice_qp_delta) & 0x3FU);
    if (!(pps->flags & V4L2_H264_PPS_FLAG_PIC_SCALING_MATRIX_PRESENT)) {
        reg |= VE_H264_SHS_QP_DEFAULT_SM;
    }
    ve_write(VE_H264_SHS_QP, reg);

    /* 7. Clear pending status/semaphore, enable IRQs, trigger slice decode */
    ve_write(VE_H264_STATUS, VE_H264_STATUS_INT_MASK);
    s_ve_irq_status = 0U;
    (void)xSemaphoreTake(s_ve_sem, 0);
    ve_write(VE_H264_CTRL, VE_H264_CTRL_INT_MASK);
    ve_write(VE_H264_TRIGGER_TYPE, VE_H264_TRIGGER_AVC_DECODE);

    if (xSemaphoreTake(s_ve_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
        printf("[cedrus] timeout waiting VE IRQ (st=0x%08lX err=0x%08lX)\n",
               (unsigned long)ve_read(VE_H264_STATUS),
               (unsigned long)ve_read(VE_H264_ERROR_CASE));
        ve_write(VE_H264_CTRL, 0U);
        ve_reset_pulse();
        ve_write(VE_MODE, VE_MODE_DISABLED);
        memset(sess->cap_ts, 0, sizeof(sess->cap_ts));
        return -1;
    }

    uint32_t st = s_ve_irq_status;
    ve_write(VE_MODE, VE_MODE_DISABLED);

    if (st & (VE_H264_STATUS_DECODE_ERR | VE_H264_STATUS_VLD_DATA_REQ)) {
        printf("[cedrus] decode error irq st=0x%08lX err=0x%08lX len=%lu\n",
               (unsigned long)st,
               (unsigned long)ve_read(VE_H264_ERROR_CASE),
               (unsigned long)nal_size);
        return -1;
    }

    return 0;
}

int bsp_cedrus_h264_decode_slice(bsp_cedrus_session_t *sess,
                                 int cap_slot, uint64_t ts,
                                 const uint8_t *nal_data, uint32_t nal_size,
                                 const struct vdec_h264_ctrls *ctrls,
                                 bool is_first_slice)
{
    if (!s_ve_inited && bsp_cedrus_init() != 0) {
        return -1;
    }
    bool locked = (s_ve_mutex != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING);
    if (locked) {
        xSemaphoreTake(s_ve_mutex, portMAX_DELAY);
    }
    int rc = h264_decode_slice_locked(sess, cap_slot, ts, nal_data, nal_size, ctrls, is_first_slice);
    s_ve_active_mode = VE_ACTIVE_NONE;
    if (locked) {
        xSemaphoreGive(s_ve_mutex);
    }
    return rc;
}

void bsp_cedrus_h264_set_secondary_out(bsp_cedrus_session_t *sess,
                                       void *dst_dma, uint32_t dst_uv_off,
                                       uint32_t sdrot_ctrl)
{
    if (!sess) return;
    sess->sd_dst_buf = dst_dma;
    sess->sd_dst_uv_off = dst_uv_off;
    sess->sd_ctrl = sdrot_ctrl;
}

int bsp_cedrus_sdrot_ex(const void *src_dma, void *dst_dma,
                        uint32_t src_w, uint32_t src_h,
                        uint32_t dst_w, uint32_t dst_h,
                        uint32_t sdrot_ctrl_raw)
{
    if (!src_dma || !dst_dma || src_w < 16U || src_h < 16U || dst_w < 16U || dst_h < 16U) {
        return -1;
    }
    /* NEVER touch bit4 on VE 0x1663 (hangs F1C200s bus!) */
    if (sdrot_ctrl_raw & BIT(4)) {
        return -2;
    }
    if (!s_ve_inited && bsp_cedrus_init() != 0) {
        return -1;
    }

    uint32_t sw = ALIGN_UP(src_w, 16U);
    uint32_t sh = ALIGN_UP(src_h, 16U);
    uint32_t dw = ALIGN_UP(dst_w, 16U);
    uint32_t dh = ALIGN_UP(dst_h, 16U);

    uint32_t src_uv_off = 0U, dst_uv_off = 0U;
    bsp_cedrus_st12_layout(sw, sh, NULL, &src_uv_off, NULL);
    bsp_cedrus_st12_layout(dw, dh, NULL, &dst_uv_off, NULL);

    uint32_t src_luma = ve_dma_addr(src_dma);
    uint32_t dst_luma = ve_dma_addr(dst_dma);

    bool locked = (s_ve_mutex != NULL && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING);
    if (locked) {
        xSemaphoreTake(s_ve_mutex, portMAX_DELAY);
    }

    s_ve_active_mode = VE_ACTIVE_SDROT;
    ve_write(VE_MODE, VE_MODE_DEC_MPEG | s_engine_select_bias);

    ve_write(VE_DEC_MPEG_SDROT_SIZE,
             (DIV_CEIL(sw, 16U) - 1U) | ((DIV_CEIL(sh, 16U) - 1U) << 16));
    ve_write(VE_DEC_MPEG_REC_LUMA, src_luma);
    ve_write(VE_DEC_MPEG_REC_CHROMA, src_luma + src_uv_off);
    ve_write(VE_DEC_MPEG_ROT_LUMA, dst_luma);
    ve_write(VE_DEC_MPEG_ROT_CHROMA, dst_luma + dst_uv_off);

    ve_write(VE_DEC_MPEG_SDROT_CTRL, sdrot_ctrl_raw);

    ve_write(VE_DEC_MPEG_STATUS, VE_DEC_MPEG_STATUS_ROTATE_CLEAR_MASK);
    s_ve_irq_status = 0U;
    (void)xSemaphoreTake(s_ve_sem, 0);

    ve_write(VE_DEC_MPEG_CTRL,
             VE_DEC_MPEG_CTRL_ROTATE_SCALE_OUT_EN |
             VE_DEC_MPEG_CTRL_ROTATE_IRQ_EN |
             VE_DEC_MPEG_CTRL_ERROR_IRQ_EN |
             VE_DEC_MPEG_CTRL_FINISH_IRQ_EN);

    /* High byte 0x05 matches RotateHw1663 blob sequence; do not omit */
    ve_write(VE_DEC_MPEG_TRIGGER, (0x05UL << 24) | VE_DEC_MPEG_TRIGGER_HW_ROTATE);

    int rc = 0;
    if (xSemaphoreTake(s_ve_sem, pdMS_TO_TICKS(250)) != pdTRUE) {
        printf("[cedrus] SDROT timeout (st=0x%08lX ctrl=0x%08lX)\n",
               (unsigned long)ve_read(VE_DEC_MPEG_STATUS), (unsigned long)sdrot_ctrl_raw);
        ve_write(VE_DEC_MPEG_CTRL, 0U);
        ve_reset_pulse();
        rc = -1;
    } else if (s_ve_irq_status & VE_DEC_MPEG_STATUS_ERROR) {
        printf("[cedrus] SDROT error irq st=0x%08lX ctrl=0x%08lX\n",
               (unsigned long)s_ve_irq_status, (unsigned long)sdrot_ctrl_raw);
        rc = -1;
    }

    ve_write(VE_MODE, VE_MODE_DISABLED);
    s_ve_active_mode = VE_ACTIVE_NONE;
    if (locked) {
        xSemaphoreGive(s_ve_mutex);
    }
    return rc;
}

int bsp_cedrus_sdrot(const void *src_dma, void *dst_dma,
                     uint32_t src_w, uint32_t src_h,
                     uint32_t angle_deg, bool hflip, bool vflip)
{
    uint32_t op = 0U;
    if (bsp_cedrus_sdrot_normalize_op(angle_deg, hflip, vflip, &op) != 0) {
        return -1;
    }
    uint32_t sw = ALIGN_UP(src_w, 16U);
    uint32_t sh = ALIGN_UP(src_h, 16U);
    uint32_t dw = (angle_deg == 90U || angle_deg == 270U) ? sh : sw;
    uint32_t dh = (angle_deg == 90U || angle_deg == 270U) ? sw : sh;
    return bsp_cedrus_sdrot_ex(src_dma, dst_dma, src_w, src_h, dw, dh, op & 0x7U);
}

#endif /* !EPASS_HOST_TEST */
