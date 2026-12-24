#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * ArkEPass USB Screen Cast TCP Framing Protocol ("CAST", 16-byte header LE)
 * Supports:
 *  - CAST_FMT_H264 (1): Annex-B H.264 access unit -> Cedrus hardware VE + SDROT
 *  - CAST_FMT_RGB565_TILE (2): Zero-dependency dirty-rect RLE565/raw tiles -> LVGL canvas
 *  - CAST_FMT_PING (0xFE): Keepalive heartbeat
 */

#define CAST_HDR_SIZE           16U
#define CAST_MAX_PAYLOAD        (512U * 1024U)

#define CAST_FMT_H264           1U
#define CAST_FMT_RGB565_TILE    2U
#define CAST_FMT_PING           0xFEU

#define CAST_FLAG_KEYFRAME      (1U << 0)
#define CAST_FLAG_LANDSCAPE     (1U << 1)

/* Tile encoding inside CAST_FMT_RGB565_TILE payload:
 *   repeat until payload exhausted:
 *     u16 x, u16 y, u16 w, u16 h, u8 codec (0=raw, 1=rle565), u8 rsv, u16 byte_len, u8 data[byte_len]
 * RLE565 token stream (pixel count = w * h):
 *   header byte b:
 *     if (b & 0x80): repeat run of (b & 0x7F) + 1 copies of next 2-byte LE RGB565 pixel
 *     else:          literal run of (b + 1) raw 2-byte LE RGB565 pixels
 */
#define CAST_TILE_HDR_SIZE      12U
#define CAST_TILE_CODEC_RAW     0U
#define CAST_TILE_CODEC_RLE565  1U

/* Reverse control packet (device -> PC, 8 bytes) */
#define CAST_CTRL_SIZE          8U
#define CAST_ACT_TOGGLE_ORIENT  1U
#define CAST_ACT_NEXT_SOURCE    2U
#define CAST_ACT_TOGGLE_PAUSE   3U
#define CAST_ACT_EXIT           4U
#define CAST_ACT_DECODE_ACK     65U /* param: 1=H.264 frame presented OK, 0=H.264 decode failed */

typedef struct {
    uint8_t  fmt;
    uint8_t  flags;
    uint16_t width;
    uint16_t height;
    uint16_t seq;
    uint32_t payload_len;
} cast_frame_hdr_t;

typedef struct {
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
    uint8_t  codec;
    uint16_t byte_len;
} cast_tile_hdr_t;

static inline uint16_t cast_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t cast_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline bool cast_proto_parse_hdr(const uint8_t buf[CAST_HDR_SIZE], cast_frame_hdr_t *out)
{
    if (!buf || !out) return false;
    if (buf[0] != 'C' || buf[1] != 'A' || buf[2] != 'S' || buf[3] != 'T') {
        return false;
    }
    out->fmt         = buf[4];
    out->flags       = buf[5];
    out->width       = cast_rd16(buf + 6);
    out->height      = cast_rd16(buf + 8);
    out->seq         = cast_rd16(buf + 10);
    out->payload_len = cast_rd32(buf + 12);
    if (out->payload_len > CAST_MAX_PAYLOAD) {
        return false;
    }
    if (out->fmt != CAST_FMT_H264 &&
        out->fmt != CAST_FMT_RGB565_TILE &&
        out->fmt != CAST_FMT_PING) {
        return false;
    }
    return true;
}

static inline bool cast_proto_parse_tile_hdr(const uint8_t *buf, size_t rem, cast_tile_hdr_t *out)
{
    if (!buf || !out || rem < CAST_TILE_HDR_SIZE) return false;
    out->x        = cast_rd16(buf + 0);
    out->y        = cast_rd16(buf + 2);
    out->w        = cast_rd16(buf + 4);
    out->h        = cast_rd16(buf + 6);
    out->codec    = buf[8];
    out->byte_len = cast_rd16(buf + 10);
    if (out->w == 0U || out->h == 0U) return false;
    if (rem < CAST_TILE_HDR_SIZE + (size_t)out->byte_len) return false;
    return true;
}

/* Decode RLE565 stream into `dst_pixels` (exact pixel_count RGB565 pixels).
 * Returns true if exact pixel_count pixels were decoded safely. */
static inline bool cast_proto_decode_rle565(const uint8_t *src, size_t src_len,
                                            uint16_t *dst_pixels, size_t pixel_count)
{
    if (!src || !dst_pixels) return false;
    size_t si = 0, di = 0;
    while (si < src_len && di < pixel_count) {
        uint8_t tag = src[si++];
        size_t run = (size_t)(tag & 0x7FU) + 1U;
        if (di + run > pixel_count) {
            return false;
        }
        if (tag & 0x80U) {
            if (si + 2U > src_len) return false;
            uint16_t px = cast_rd16(src + si);
            si += 2U;
            for (size_t k = 0; k < run; k++) {
                dst_pixels[di++] = px;
            }
        } else {
            size_t bytes = run * 2U;
            if (si + bytes > src_len) return false;
            for (size_t k = 0; k < run; k++) {
                dst_pixels[di++] = cast_rd16(src + si);
                si += 2U;
            }
        }
    }
    return di == pixel_count;
}

static inline void cast_proto_build_ctrl(uint8_t out[CAST_CTRL_SIZE],
                                         uint8_t action, uint8_t param, uint32_t seq)
{
    out[0] = 'C';
    out[1] = 'K';
    out[2] = action;
    out[3] = param;
    out[4] = (uint8_t)(seq & 0xFFU);
    out[5] = (uint8_t)((seq >> 8) & 0xFFU);
    out[6] = (uint8_t)((seq >> 16) & 0xFFU);
    out[7] = (uint8_t)((seq >> 24) & 0xFFU);
}
