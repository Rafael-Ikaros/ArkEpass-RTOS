#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Lilith 60 FPS Pre-Rendered H.264 State-Machine Pack ("LPK1")
 *
 * Binary layout (all fields little-endian, 100% backward compatible):
 *   [0 .. 63]                     lpk_header_t (64 bytes)
 *   [table_offset .. +N*64)       lpk_clip_entry_t[clip_count]
 *   [clip.frame_table_off ..)     uint32_t frame_len[clip.frame_count]
 *   [clip.data_offset ..)         Contiguous Annex-B H.264 Access Units
 *                                 (Frame 0 always starts with SPS + PPS + IDR)
 */

#define LPK_MAGIC                   0x314B504CUL /* "LPK1" LE */
#define LPK_VERSION                 1U
#define LPK_MAX_CLIPS               64U          /* Per-pack clip limit */
#define LPK_MAX_PACKS               16U          /* Max modular .lpack files mounted */
#define LPK_MAX_TOTAL_CLIPS         256U         /* Max total clips across all packs */
#define LPK_SAVE_MAGIC              0x3156534CUL /* "LSV1" LE */
#define LPK_SAVE_VERSION            1U

/* Clip category values (uint8_t) */
#define LPK_CAT_IDLE_STAND          0U  /* 便服站立待机 */
#define LPK_CAT_INTERACT            1U  /* 站立互动 */
#define LPK_CAT_IDLE_SIT            2U  /* 沙发/坐姿待机 */
#define LPK_CAT_IDLE_SLEEP          3U  /* 睡衣睡眠待机 */
#define LPK_CAT_SHOW                4U  /* 开场剧场 show_01..show_014 */
#define LPK_CAT_IDLE_LIE            5U  /* 睡衣趴卧/被窝待机 lie_pajamas_idle */
#define LPK_CAT_IDLE_PAJAMA_STAND   6U  /* 睡衣站立待机 stand_pajamas_idle */
#define LPK_CAT_SIT_INTERACT        7U  /* 坐姿/沙发互动 */
#define LPK_CAT_LIE_INTERACT        8U  /* 趴卧互动 */
#define LPK_CAT_SLEEP_INTERACT      9U  /* 睡眠互动 */
#define LPK_CAT_TRANSITION          10U /* 姿态过渡链 */
#define LPK_CAT_CLOSET_HAT          11U /* 衣橱头饰/帽子套装 */
#define LPK_CAT_CLOSET_GLASSES      12U /* 衣橱眼镜/脸饰套装 */
#define LPK_CAT_CLOSET_SOFA         13U /* 衣橱沙发样式 */
#define LPK_CAT_CLOSET_BEDDING      14U /* 衣橱床品被褥 */
#define LPK_CAT_BIRTHDAY            15U /* 生日庆祝/下午茶甜点 */
#define LPK_CAT_WALK_NEGLECT        16U /* 左右巡逻散步 + 疏忽躲猫猫 */
#define LPK_CAT_EMOTION             17U /* Track 1 情绪表情合成切片 */
#define LPK_CAT_MUSIC               18U /* 听歌律动演出 */

/* Clip flag bits */
#define LPK_FLAG_LOOP               (1U << 0)
#define LPK_FLAG_RETURN_IDLE        (1U << 1)

typedef struct {
    uint32_t magic;         /* LPK_MAGIC ("LPK1") */
    uint16_t version;       /* LPK_VERSION (1) */
    uint16_t width;         /* Frame width (default 360) */
    uint16_t height;        /* Frame height (default 640) */
    uint16_t fps_num;       /* Frame rate numerator (default 60) */
    uint16_t fps_den;       /* Frame rate denominator (default 1) */
    uint16_t reserved;      /* 0 (explicit 4-byte alignment padding) */
    uint32_t clip_count;    /* 1 .. LPK_MAX_CLIPS */
    uint32_t table_offset;  /* Byte offset of lpk_clip_entry_t[0] (default 64) */
    uint32_t flags;         /* Pack-level flags (0) */
    char     pack_name[36]; /* UTF-8 null-terminated pack title */
} lpk_header_t;

_Static_assert(sizeof(lpk_header_t) == 64U, "lpk_header_t must be 64 bytes");

typedef struct {
    char     id[24];          /* ASCII animation id (e.g. "stand_casual_idle") */
    char     label[24];       /* UTF-8 display label (e.g. "便服待机") */
    uint8_t  category;        /* LPK_CAT_* */
    uint8_t  flags;           /* LPK_FLAG_* */
    uint16_t frame_count;     /* Number of H.264 Access Units in this clip */
    uint32_t frame_table_off; /* Byte offset of uint32_t frame_len[frame_count] */
    uint32_t data_offset;     /* Byte offset of first Access Unit */
    uint32_t data_size;       /* Total byte size of all Access Units in this clip */
} lpk_clip_entry_t;

_Static_assert(sizeof(lpk_clip_entry_t) == 64U, "lpk_clip_entry_t must be 64 bytes");

#ifdef __cplusplus
}
#endif
