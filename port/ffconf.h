#pragma once

/* FatFs R0.16 configuration for ArkEPass (target & host test compatible) */
#define FFCONF_DEF      80386

#define FF_FS_READONLY  0
#define FF_FS_MINIMIZE  0
#define FF_USE_FIND     1
#define FF_USE_MKFS     1
#define FF_USE_FASTSEEK 1
#define FF_USE_EXPAND   0
#define FF_USE_CHMOD    0
#define FF_USE_LABEL    1
#define FF_USE_FORWARD  0
#define FF_USE_STRFUNC  1
#define FF_PRINT_LLI    1
#define FF_PRINT_FLOAT  0
#define FF_STRF_ENCODE  3   /* UTF-8 string functions */

#define FF_CODE_PAGE    936 /* Simplified Chinese OEM fallback */
#define FF_USE_LFN      3   /* Dynamic LFN working buffer on heap */
#define FF_MAX_LFN      255
#define FF_LFN_UNICODE  2   /* UTF-8 TCHAR = char */
#define FF_LFN_BUF      255
#define FF_SFN_BUF      12

#define FF_FS_RPATH     2   /* Enable f_chdir / f_chdrive / f_getcwd */
#define FF_PATH_DEPTH   10

#define FF_VOLUMES      2   /* 0: SD/TF card, 1: SPI-NAND DHARA FTL */
#define FF_STR_VOLUME_ID 0
#define FF_VOLUME_STRS  "SD","NAND"
#define FF_MULTI_PARTITION 0

#define FF_MIN_SS       512
#define FF_MAX_SS       2048
#define FF_LBA64        0
#define FF_MIN_GPT      0x10000000
/* Disable synchronous per-cluster TRIM during f_unlink: deleting multi-MB MP4s
 * on SPI-NAND DHARA FTL otherwise blocks NAND mutex for 15-45s and starves USB EPM.
 * DHARA automatically reclaims and wear-levels overwritten sectors. */
#define FF_USE_TRIM     0

#define FF_FS_TINY      0
#define FF_FS_EXFAT     1
#define FF_FS_NORTC     1
#define FF_NORTC_MON    12
#define FF_NORTC_MDAY   18
#define FF_NORTC_YEAR   2026
#define FF_FS_CRTIME    0
#define FF_FS_NOFSINFO  0
#define FF_FS_LOCK      24

#ifdef EPASS_HOST_TEST
#define FF_FS_REENTRANT 0
#else
#define FF_FS_REENTRANT 1
#endif
#define FF_FS_TIMEOUT   15000
