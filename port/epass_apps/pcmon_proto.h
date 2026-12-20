#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * ArkEPass PC Performance Monitor UDP Binary Protocol ("PCM1", 128 bytes LE)
 * Shared between FreeRTOS app_pc_monitor and Windows ArkEPass Desktop Toolbox.
 */

#define PCMON_PKT_SIZE        128U
#define PCMON_PROTO_VER       1U

#define PCMON_FLAG_CPU_TEMP   (1U << 0)
#define PCMON_FLAG_GPU        (1U << 1)
#define PCMON_FLAG_GPU_TEMP   (1U << 2)
#define PCMON_FLAG_VRAM       (1U << 3)
#define PCMON_FLAG_GPU_POWER  (1U << 4)

typedef struct {
    uint8_t  version;
    uint8_t  flags;
    uint16_t seq;

    uint16_t cpu_pct_x10;    /* 0..1000 => 0.0%..100.0% */
    uint16_t cpu_freq_mhz;
    int16_t  cpu_temp_x10;   /* 0.1 degC, <0 means N/A */

    uint16_t gpu_pct_x10;    /* 0..1000 => 0.0%..100.0% */
    int16_t  gpu_temp_x10;   /* 0.1 degC, <0 means N/A */
    uint16_t gpu_power_x10;  /* 0.1 W */

    uint32_t vram_used_mb;
    uint32_t vram_total_mb;
    uint32_t ram_used_mb;
    uint32_t ram_total_mb;

    uint32_t net_rx_kbps;
    uint32_t net_tx_kbps;
    uint32_t disk_read_kbps;
    uint32_t disk_write_kbps;
    uint32_t uptime_s;

    uint8_t  hh;
    uint8_t  mm;
    uint8_t  ss;

    char     host_name[24];
    char     gpu_name[36];
} pcmon_packet_t;

static inline uint16_t pcmon_rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t pcmon_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint16_t pcmon_crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static inline bool pcmon_proto_decode(const uint8_t *buf, size_t len, pcmon_packet_t *out)
{
    if (!buf || !out || len < PCMON_PKT_SIZE) {
        return false;
    }
    if (buf[0] != 'P' || buf[1] != 'C' || buf[2] != 'M' || buf[3] != '1') {
        return false;
    }
    uint8_t ver = buf[4];
    if (ver != PCMON_PROTO_VER) {
        return false;
    }
    uint16_t want_crc = pcmon_rd16(buf + 124);
    uint16_t got_crc  = pcmon_crc16_ccitt(buf, 124);
    if (want_crc != got_crc) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->version        = ver;
    out->flags          = buf[5];
    out->seq            = pcmon_rd16(buf + 6);
    out->cpu_pct_x10    = pcmon_rd16(buf + 8);
    out->cpu_freq_mhz   = pcmon_rd16(buf + 10);
    out->cpu_temp_x10   = (int16_t)pcmon_rd16(buf + 12);
    out->gpu_pct_x10    = pcmon_rd16(buf + 14);
    out->gpu_temp_x10   = (int16_t)pcmon_rd16(buf + 16);
    out->gpu_power_x10  = pcmon_rd16(buf + 18);
    out->vram_used_mb   = pcmon_rd32(buf + 20);
    out->vram_total_mb  = pcmon_rd32(buf + 24);
    out->ram_used_mb    = pcmon_rd32(buf + 28);
    out->ram_total_mb   = pcmon_rd32(buf + 32);
    out->net_rx_kbps    = pcmon_rd32(buf + 36);
    out->net_tx_kbps    = pcmon_rd32(buf + 40);
    out->disk_read_kbps = pcmon_rd32(buf + 44);
    out->disk_write_kbps= pcmon_rd32(buf + 48);
    out->uptime_s       = pcmon_rd32(buf + 52);
    out->hh             = buf[56];
    out->mm             = buf[57];
    out->ss             = buf[58];

    memcpy(out->host_name, buf + 60, sizeof(out->host_name) - 1U);
    out->host_name[sizeof(out->host_name) - 1U] = '\0';
    memcpy(out->gpu_name, buf + 84, sizeof(out->gpu_name) - 1U);
    out->gpu_name[sizeof(out->gpu_name) - 1U] = '\0';

    if (out->cpu_pct_x10 > 1000U) out->cpu_pct_x10 = 1000U;
    if (out->gpu_pct_x10 > 1000U) out->gpu_pct_x10 = 1000U;
    return true;
}
