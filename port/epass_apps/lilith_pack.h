#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Lilith 60 FPS Pre-Rendered H.264 State-Machine Pack ("LPK1")
 * + Optional Real-Time Head-Tracked Accessory Overlay Extension ("LOV1" / "LOV2")
 *
 * Binary layout (all fields little-endian, 100% backward compatible):
 *   [0 .. 63]                     lpk_header_t (64 bytes)
 *   [table_offset .. +N*64)       lpk_clip_entry_t[clip_count]
 *   [clip.frame_table_off ..)     uint32_t frame_len[clip.frame_count]
 *   [clip.data_offset ..)         Contiguous Annex-B H.264 Access Units
 *                                 (Frame 0 always starts with SPS + PPS + IDR)
 *
 * Optional LOV1 / LOV2 trailer (located at EOF - 16):
 *   [sprite.data_offset ..)       Compressed RGBA PNG accessory sprites
 *   [footer.sprite_off ..)        lpk_ov_sprite_t[sprite_count] (64 bytes each)
 *                                 - LOV2: pivot_x/pivot_y referenced to front_head (HAT)
 *                                   or front_sp_sunglasses (GLASSES) respectively
 *   [clip_track_off[i] ..)        - LOV1: lpk_head_pose_t[clip[i].frame_count] (8B/frame)
 *                                 - LOV2: lpk_dual_pose_t[clip[i].frame_count] (16B/frame)
 *   [footer.track_tab_off ..)     uint32_t clip_track_off[clip_count] (0 = no track)
 *   [EOF - 16 .. EOF)             lpk_ov_footer_t (16 bytes; magic = LOV1 or LOV2)
 */

#define LPK_MAGIC                   0x314B504CUL /* "LPK1" LE */
#define LPK_VERSION                 1U
#define LPK_MAX_CLIPS               256U         /* Single-pack clip limit */
#define LPK_MAX_PACKS               16U          /* Max modular .lpack files mounted */
#define LPK_MAX_OUTFITS             32U          /* Max native outfit packs in outfits/*.lpack */
#define LPK_MAX_TOTAL_CLIPS         256U         /* Max total active clips */
#define LPK_SAVE_MAGIC              0x3156534CUL /* "LSV1" LE */
#define LPK_SAVE_VERSION            3U

/* Legacy 2D overlay ("LOV1" / "LOV2") constants retained for header backward compatibility */
#define LPK_OV_MAGIC                0x31564F4CUL /* "LOV1" LE (legacy single-anchor) */
#define LPK_OV_MAGIC_V2             0x32564F4CUL /* "LOV2" LE (dual-anchor hat + glasses) */
#define LPK_OV_MAX_SPRITES          32U
#define LPK_OV_SLOT_HAT             0U
#define LPK_OV_SLOT_GLASSES         1U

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

typedef struct {
    int16_t  x_q4;      /* 头部锚点屏幕 X * 16 (360x640 基准坐标) */
    int16_t  y_q4;      /* 头部锚点屏幕 Y * 16 */
    int16_t  rot_q4;    /* 相对参考姿态的顺时针旋转角(度) * 16 */
    uint16_t scale_q8;  /* 相对参考姿态的缩放 * 256 (0 表示该帧隐藏叠层) */
} lpk_head_pose_t;

_Static_assert(sizeof(lpk_head_pose_t) == 8U, "lpk_head_pose_t must be 8 bytes");

typedef struct {
    lpk_head_pose_t hat;     /* 追踪 front_head（13 款头饰） */
    lpk_head_pose_t glasses; /* 追踪 front_glasses/front_sp_sunglasses（6 款眼镜/脸饰） */
} lpk_dual_pose_t;

_Static_assert(sizeof(lpk_dual_pose_t) == 16U, "lpk_dual_pose_t must be 16 bytes");

typedef struct {
    char     id[20];       /* 如 "ov_hat_blackcat", "ov_gls_sun" */
    char     label[20];    /* UTF-8 中文名，如 "黑猫耳", "酷酷墨镜" */
    uint8_t  slot_type;    /* LPK_OV_SLOT_HAT (0) / LPK_OV_SLOT_GLASSES (1) */
    uint8_t  reserved;     /* 0 */
    uint16_t w;            /* 贴图宽 (px) */
    uint16_t h;            /* 贴图高 (px) */
    int16_t  pivot_x;      /* 头部锚点相对贴图左上角的 X 偏移 (px) */
    int16_t  pivot_y;      /* 头部锚点相对贴图左上角的 Y 偏移 (px) */
    uint16_t reserved2;    /* 0 (explicit 4-byte alignment padding) */
    uint32_t data_offset;  /* 文件内 PNG 压缩数据偏移 */
    uint32_t data_size;    /* PNG 字节数 */
    uint32_t reserved3;    /* 0 */
} lpk_ov_sprite_t;

_Static_assert(sizeof(lpk_ov_sprite_t) == 64U, "lpk_ov_sprite_t must be 64 bytes");

typedef struct {
    uint32_t magic;         /* LPK_OV_MAGIC ("LOV1") or LPK_OV_MAGIC_V2 ("LOV2") */
    uint32_t sprite_off;    /* lpk_ov_sprite_t[sprite_count] 偏移 */
    uint32_t sprite_count;  /* 1 .. LPK_OV_MAX_SPRITES */
    uint32_t track_tab_off; /* uint32_t clip_track_off[clip_count] 偏移 (0 表示该切片无追踪) */
} lpk_ov_footer_t;

_Static_assert(sizeof(lpk_ov_footer_t) == 16U, "lpk_ov_footer_t must be 16 bytes");

#ifdef __cplusplus
}
#endif
