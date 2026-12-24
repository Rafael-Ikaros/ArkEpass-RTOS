#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef EPASS_HOST_TEST
#include "vdec/vdec.h"
#endif

#define BSP_CEDRUS_MAX_CAP_BUFS 18U

/* SDROT hardware operation codes (0x1D4[2:0] on VE 0x1663; NEVER touch bit4!) */
#define BSP_CEDRUS_SDROT_OP_0       0U
#define BSP_CEDRUS_SDROT_OP_90      1U
#define BSP_CEDRUS_SDROT_OP_180     2U
#define BSP_CEDRUS_SDROT_OP_270     3U
#define BSP_CEDRUS_SDROT_OP_HMIRROR 4U
#define BSP_CEDRUS_SDROT_OP_VMIRROR 5U

/* Pure ST12 layout & SDROT opcode helpers (host-testable) */
int  bsp_cedrus_sdrot_normalize_op(uint32_t angle_deg, bool hflip, bool vflip, uint32_t *out_op);
void bsp_cedrus_st12_layout(uint32_t width, uint32_t height,
                            uint32_t *out_stride, uint32_t *out_uv_offset,
                            uint32_t *out_sizeimage);

#ifndef EPASS_HOST_TEST

typedef struct {
    bool     active;
    uint32_t width;
    uint32_t height;
    uint32_t cap_width;       /* ALIGN(width, 32) */
    uint32_t cap_height;      /* ALIGN(height, 32) */
    uint32_t cap_stride;      /* == cap_width */
    uint32_t cap_uv_offset;   /* cap_stride * cap_height */
    uint32_t cap_sizeimage;   /* cap_uv_offset + cap_stride * ALIGN(cap_height, 64) / 2 */
    uint32_t cap_count;
    uint32_t max_nal_size;

    void    *src_buf;         /* DMA pool bitstream buffer */
    void    *pic_info_buf;
    size_t   pic_info_size;
    void    *neighbor_info_buf;
    void    *deblk_buf;
    void    *intra_pred_buf;

    void    *cap_bufs[BSP_CEDRUS_MAX_CAP_BUFS];
    void    *mv_col_bufs[BSP_CEDRUS_MAX_CAP_BUFS];
    size_t   mv_col_sizes[BSP_CEDRUS_MAX_CAP_BUFS];
    uint64_t cap_ts[BSP_CEDRUS_MAX_CAP_BUFS];
    uint8_t  cap_pic_type[BSP_CEDRUS_MAX_CAP_BUFS];

    /* Optional H.264 secondary scale/rotate output (VE_H264_SDROT_CTRL 0x240) */
    void    *sd_dst_buf;
    uint32_t sd_dst_uv_off;
    uint32_t sd_ctrl;
} bsp_cedrus_session_t;

int  bsp_cedrus_init(void);
int  bsp_cedrus_session_open(bsp_cedrus_session_t *sess,
                             uint32_t width, uint32_t height,
                             uint32_t cap_count, uint32_t max_nal_size);
void bsp_cedrus_session_close(bsp_cedrus_session_t *sess);
int  bsp_cedrus_h264_decode_slice(bsp_cedrus_session_t *sess,
                                  int cap_slot, uint64_t ts,
                                  const uint8_t *nal_data, uint32_t nal_size,
                                  const struct vdec_h264_ctrls *ctrls,
                                  bool is_first_slice);
void bsp_cedrus_h264_set_secondary_out(bsp_cedrus_session_t *sess,
                                       void *dst_dma, uint32_t dst_uv_off,
                                       uint32_t sdrot_ctrl);

/* Hardware ST12 (32x32 tiled NV12) frame rotation/flip via VE MPEG SDROT unit.
 * Mutex-serialized with H.264 decode. For 90/270 deg, dst buffer has swapped W/H. */
int  bsp_cedrus_sdrot(const void *src_dma, void *dst_dma,
                      uint32_t src_w, uint32_t src_h,
                      uint32_t angle_deg, bool hflip, bool vflip);

/* Extended VE MPEG SDROT with explicit dst dimensions and raw 0x1D4 control word
 * (bit 4 is rejected to prevent F1C200s bus hang). */
int  bsp_cedrus_sdrot_ex(const void *src_dma, void *dst_dma,
                         uint32_t src_w, uint32_t src_h,
                         uint32_t dst_w, uint32_t dst_h,
                         uint32_t sdrot_ctrl_raw);

#endif /* !EPASS_HOST_TEST */
