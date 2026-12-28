#pragma once

#include <stddef.h>
#include <stdint.h>

/* ============================================================================
 * Shared firmware image header, A/B bootctrl, handoff & Universal EPU container
 * ============================================================================ */

#define EPASS_FW_MAGIC               0x57465045UL /* "EPFW" little-endian */
#define EPASS_FW_VERSION_V1          1U
#define EPASS_FW_VERSION             2U
#define EPASS_FW_LOAD_ADDR           0x80008000UL
#define EPASS_FW_MAX_SIZE            (7U * 1024U * 1024U + 768U * 1024U) /* 7.75 MiB (fits 8 MiB slot + bad-block slack) */
#define EPASS_BL_LOAD_ADDR           0x81008000UL
#define EPASS_BL_MAX_SIZE            (384U * 1024U) /* 384 KiB (fits 512 KiB Bootloader slot + bad-block slack) */

/* Target SoC identifiers (shared across EPFW v2, EPU universal container, SPL & OTA) */
#define EPASS_SOC_ANY_F1C            0x00166300UL /* Family mask: Allwinner F1C100s / F1C200s (suniv) */
#define EPASS_SOC_SUNIV_F1C100S      0x00166301UL /* F1C100s (32 MiB DDR1, ARM926EJ-S) */
#define EPASS_SOC_SUNIV_F1C200S      0x00166302UL /* F1C200s (64 MiB DDR1, ARM926EJ-S) */
#define EPASS_SOC_SUN20I_D1S         0x00185901UL /* D1s / F133 (64 MiB DDR2, XuanTie C906 RV64GC) */
#define EPASS_SOC_FAMILY_MASK        0xFFFFFF00UL

/* SPI-NAND W25N01GV A/B + Bootloader Partition Table (128 MiB = 1024 blocks x 128 KiB, 64 pages/block x 2 KiB) */
#define EPASS_NAND_SPL_BLOCK_A       0U   /* 0x000000 - 0x020000: Primary eGON.BT0 SPL */
#define EPASS_NAND_SPL_BLOCK_B       1U   /* 0x020000 - 0x040000: Redundant eGON.BT0 SPL */
#define EPASS_NAND_BOOTCTRL_BLOCK_A  2U   /* 0x040000 - 0x060000: A/B Boot Control Metadata A */
#define EPASS_NAND_BOOTCTRL_BLOCK_B  3U   /* 0x060000 - 0x080000: A/B Boot Control Metadata B (ping-pong) */
#define EPASS_NAND_BL_START          4U   /* 0x080000 - 0x100000: 4 blocks = 512 KiB Standalone Bootloader */
#define EPASS_NAND_BL_NUM_BLOCKS     4U
#define EPASS_NAND_SLOT_A_START      8U   /* 0x100000 - 0x900000: 64 blocks = 8.0 MiB FW Slot A */
#define EPASS_NAND_SLOT_B_START      72U  /* 0x900000 - 0x1100000: 64 blocks = 8.0 MiB FW Slot B */
#define EPASS_NAND_SLOT_NUM_BLOCKS   64U
#define EPASS_NAND_DATA_START_BLOCK  136U /* 0x1100000 - 0x8000000: 888 blocks = 111.0 MiB raw DHARA+FatFs */

/* Legacy aliases pointing to Slot A */
#define EPASS_NAND_FW_START_BLOCK    EPASS_NAND_SLOT_A_START
#define EPASS_NAND_FW_NUM_BLOCKS     EPASS_NAND_SLOT_NUM_BLOCKS

/* TF / SD Card layout (512-byte sectors) */
#define EPASS_SD_SPL_SECTOR          16U    /* 8 KiB (F1C100s BROM SD boot offset) */
#define EPASS_SD_FW_SECTOR           128U   /* 64 KiB (EPFW header + epass-rtos.bin) */
#define EPASS_SD_BL_SECTOR           20480U /* 10 MiB (Optional Stage-1.5 Bootloader EPFW) */
#define EPASS_SD_FAT_START_SECTOR    24576U /* 12 MiB (MBR Partition 1 FAT32 data) */

/* Fixed DRAM handoff slot between SPL and FreeRTOS (safely below MMU L1 table @ 0x80004000) */
#define EPASS_BOOT_HANDOFF_ADDR      0x80003F00UL
#define EPASS_BOOT_HANDOFF_MAGIC     0x48425045UL /* "EPBH" LE */

#define EPASS_BOOT_SRC_UNKNOWN       0U
#define EPASS_BOOT_SRC_SD            1U
#define EPASS_BOOT_SRC_NAND_A        2U
#define EPASS_BOOT_SRC_NAND_B        3U

typedef struct {
    uint32_t magic;         /* EPASS_FW_MAGIC */
    uint32_t version;       /* EPASS_FW_VERSION_V1 or EPASS_FW_VERSION (2) */
    uint32_t payload_len;   /* bytes of epass-rtos.bin */
    uint32_t load_addr;     /* 0x80008000 */
    uint32_t entry_addr;    /* 0x80008000 */
    uint32_t payload_crc;   /* IEEE CRC32 of payload */
    uint32_t header_crc;    /* IEEE CRC32 of 64-byte header with header_crc=0 */
    uint32_t soc_id;        /* v1: 0 (legacy F1C); v2: EPASS_SOC_* */
    char     build_tag[32]; /* null-terminated ASCII tag */
} epass_fw_hdr_t;

_Static_assert(sizeof(epass_fw_hdr_t) == 64U, "epass_fw_hdr_t must be 64 bytes");

/* Ping-pong A/B Boot Control metadata stored at Block 2 & Block 3 (Page 0) */
#define EPASS_BOOTCTRL_MAGIC         0x43425045UL /* "EPBC" LE */
#define EPASS_BOOTCTRL_VERSION       1U
#define EPASS_BOOTCTRL_DEFAULT_TRIES 3U

#define EPASS_BOOT_MODE_NORMAL       0U
#define EPASS_BOOT_MODE_BOOTLOADER   1U /* One-shot: SPL enters Standalone Bootloader and clears flag */
#define EPASS_BOOT_MODE_SKIP_BL_KEY  2U /* One-shot: SPL skips LRADC hotkey after FEL flash reboot */

typedef struct {
    uint32_t magic;          /* EPASS_BOOTCTRL_MAGIC */
    uint32_t version;        /* EPASS_BOOTCTRL_VERSION */
    uint32_t seq;            /* Monotonic write sequence number */
    uint8_t  active_slot;    /* Preferred slot to boot: 0 = Slot A, 1 = Slot B */
    uint8_t  confirmed_slot; /* Last confirmed healthy slot: 0 = A, 1 = B */
    uint8_t  trial_pending;  /* 1 = active_slot is an unconfirmed OTA trial */
    uint8_t  tries_left;     /* Remaining boot attempts before auto-rollback */
    uint32_t slot_a_crc;     /* Last written payload CRC32 of Slot A (informational) */
    uint32_t slot_b_crc;     /* Last written payload CRC32 of Slot B (informational) */
    uint32_t rollback_count; /* Cumulative auto-rollback counter */
    uint8_t  boot_mode;      /* EPASS_BOOT_MODE_* (one-shot request from RTOS) */
    uint8_t  boot_mode_pad[3];
    uint32_t reserved[7];
    uint32_t crc32;          /* IEEE CRC32 of bytes [0 .. offsetof(crc32)) */
} epass_bootctrl_t;

_Static_assert(sizeof(epass_bootctrl_t) == 64U, "epass_bootctrl_t must be 64 bytes");

/* SPL -> FreeRTOS runtime handoff block placed at EPASS_BOOT_HANDOFF_ADDR */
typedef struct {
    uint32_t magic;          /* EPASS_BOOT_HANDOFF_MAGIC */
    uint32_t version;        /* 1 */
    uint8_t  booted_slot;    /* 0 = Slot A, 1 = Slot B */
    uint8_t  boot_source;    /* EPASS_BOOT_SRC_* */
    uint8_t  was_trial;      /* 1 if SPL booted an unconfirmed trial slot */
    uint8_t  rolled_back;    /* 1 if SPL auto-rolled back from failed trial */
    uint32_t dram_mib;       /* Probed DRAM size in MiB (32 or 64) */
    uint32_t soc_id;         /* Probed runtime SoC ID */
    uint32_t spl_load_ms;    /* Firmware load + CRC32 elapsed ms */
    uint32_t bootctrl_seq;   /* Active bootctrl sequence number */
    char     build_tag[32];  /* Booted EPFW build_tag copy */
    uint32_t crc32;          /* IEEE CRC32 of bytes [0 .. offsetof(crc32)) */
} epass_boot_handoff_t;

_Static_assert(sizeof(epass_boot_handoff_t) == 64U, "epass_boot_handoff_t must be 64 bytes");

/* ============================================================================
 * Universal Multi-SoC Fat Container (.epu) — single file for F1C200s + D1s
 * ============================================================================ */
#define EPASS_EPU_MAGIC              0x31555045UL /* "EPU1" LE */
#define EPASS_EPU_VERSION            1U
#define EPASS_EPU_MAX_ENTRIES        4U

typedef struct {
    uint32_t soc_id;         /* EPASS_SOC_SUNIV_F1C200S / EPASS_SOC_SUN20I_D1S */
    uint32_t arch_flags;     /* 0 = ARM926EJ-S, 1 = RV64GC C906 */
    uint32_t epfw_offset;    /* Byte offset of embedded EPFW inside .epu file */
    uint32_t epfw_size;      /* Byte length of embedded EPFW */
    uint32_t epfw_crc32;     /* IEEE CRC32 of the entire embedded EPFW blob */
    uint32_t spl_offset;     /* Optional: SPI-NAND SPL offset (0 if omitted) */
    uint32_t spl_size;       /* Optional: SPI-NAND SPL size (0 if omitted) */
    uint32_t spl_crc32;      /* IEEE CRC32 of SPL blob */
} epass_epu_entry_t;

_Static_assert(sizeof(epass_epu_entry_t) == 32U, "epass_epu_entry_t must be 32 bytes");

typedef struct {
    uint32_t magic;          /* EPASS_EPU_MAGIC */
    uint32_t version;        /* EPASS_EPU_VERSION */
    uint32_t entry_count;    /* 1 .. EPASS_EPU_MAX_ENTRIES */
    uint32_t header_crc;     /* IEEE CRC32 of entire header+entries with header_crc=0 */
    char     release_tag[32];
    uint32_t bl_offset;      /* Optional: embedded Standalone Bootloader EPFW offset (0 if omitted) */
    uint32_t bl_size;        /* Optional: embedded Standalone Bootloader EPFW byte size */
    uint32_t bl_crc32;       /* Optional: IEEE CRC32 of embedded Bootloader EPFW */
    uint32_t reserved;
    epass_epu_entry_t entries[EPASS_EPU_MAX_ENTRIES];
} epass_epu_hdr_t;

_Static_assert(sizeof(epass_epu_hdr_t) == 192U, "epass_epu_hdr_t must be 192 bytes");

/* ============================================================================
 * RAM-Assisted High-Speed FEL Flasher Job Descriptor ("RFJ1", 64 bytes)
 * Placed at EPASS_RAMFLASH_JOB_ADDR (0x80F00000) by ArkEPass-Flasher.exe via
 * `xfel ddr` + `xfel write` + `xfel exec 0x81008000` (fits inside 32 MiB F1C100s).
 * ============================================================================ */
#define EPASS_RAMFLASH_MAGIC            0x314A4652UL /* "RFJ1" LE */
#define EPASS_RAMFLASH_VERSION          1U
#define EPASS_RAMFLASH_EPU_ADDR         0x80008000UL
#define EPASS_RAMFLASH_THEME_ADDR       0x80700000UL
#define EPASS_RAMFLASH_THEME_MAX_SIZE   (7U * 1024U * 1024U)
#define EPASS_RAMFLASH_JOB_ADDR         0x80F00000UL

#define EPASS_RAMFLASH_FLAG_ERASE_ALL   (1U << 0) /* Whole-chip SPI-NAND erase (skip bad blocks) */
#define EPASS_RAMFLASH_FLAG_PRECONFIG   (1U << 1) /* Format clean FAT + write preselected syscfg */
#define EPASS_RAMFLASH_FLAG_AUTO_REBOOT (1U << 2) /* Watchdog reboot automatically on success */

#define EPASS_RAMFLASH_BOOT_HW_WIZARD   0U /* hw_configured=0, onboarding_done=0 */
#define EPASS_RAMFLASH_BOOT_QUICK_START 1U /* hw_configured=1, onboarding_done=0 */
#define EPASS_RAMFLASH_BOOT_MAIN_SCREEN 2U /* hw_configured=1, onboarding_done=1 */

typedef struct {
    uint32_t magic;          /* EPASS_RAMFLASH_MAGIC ("RFJ1") */
    uint32_t version;        /* EPASS_RAMFLASH_VERSION (1) */
    uint32_t flags;          /* EPASS_RAMFLASH_FLAG_* */
    uint32_t epu_addr;       /* DRAM address of uploaded .epu blob (0x80008000) */
    uint32_t epu_size;       /* Byte length of uploaded .epu blob */
    uint32_t epu_crc32;      /* IEEE CRC32 of uploaded .epu blob */
    uint8_t  board_rev;      /* EPASS_BOARD_REV_0_2..B0_1 */
    uint8_t  screen_type;    /* EPASS_SCREEN_LAOWU..LCD10_SSD2828 */
    uint8_t  swap_br;        /* 0 or 1 */
    uint8_t  boot_mode;      /* EPASS_RAMFLASH_BOOT_* */
    uint8_t  brightness;     /* 1..9 (0 => default 6) */
    uint8_t  ui_theme;       /* Legacy hint (0xFF = keep default / use theme pack) */
    uint8_t  reserved_pad[2];/* bytes 30..31: explicit 4-byte alignment padding */
    uint32_t theme_addr;     /* bytes 32..35: Optional DRAM address of TPK1 theme bundle (0 = none) */
    uint32_t theme_size;     /* bytes 36..39: Byte length of TPK1 bundle (0 = none / built-in PRTS) */
    uint32_t theme_crc32;    /* bytes 40..43: IEEE CRC32 of entire TPK1 bundle */
    uint8_t  reserved[16];   /* bytes 44..59 */
    uint32_t crc32;          /* bytes 60..63: IEEE CRC32 of bytes [0 .. offsetof(crc32)) */
} epass_ramflash_job_t;

_Static_assert(sizeof(epass_ramflash_job_t) == 64U, "epass_ramflash_job_t must be 64 bytes");

/* ============================================================================
 * Flat External Theme Pack Container ("TPK1") for RAM-assisted FEL flashing
 * Layout: [epass_theme_pack_hdr_t (48B)]
 *         [epass_theme_pack_entry_t * file_count (56B each)]
 *         [raw file payloads ...]
 * - header_crc32  = IEEE CRC32 of hdr bytes [0 .. offsetof(header_crc32))
 * - payload_crc32 = IEEE CRC32 of payload bytes [sizeof(hdr) + file_count*sizeof(entry) .. total_size)
 * - entry.data_offset is absolute byte offset within TPK1 blob (>= data region start)
 * - entry.data_crc32  = IEEE CRC32 of [data_offset .. data_offset + data_size)
 * ============================================================================ */
#define EPASS_THEME_PACK_MAGIC      0x314B5054UL /* "TPK1" LE */
#define EPASS_THEME_PACK_VERSION    1U
#define EPASS_THEME_ID_MAX          23U
#define EPASS_THEME_PACK_MAX_FILES  32U

typedef struct {
    uint32_t magic;                      /* EPASS_THEME_PACK_MAGIC ("TPK1") */
    uint32_t version;                    /* EPASS_THEME_PACK_VERSION (1) */
    char     theme_id[EPASS_THEME_ID_MAX + 1U]; /* 24B null-terminated [a-z0-9_-] */
    uint32_t file_count;                 /* 1 .. EPASS_THEME_PACK_MAX_FILES */
    uint32_t total_size;                 /* Total byte size of TPK1 blob */
    uint32_t payload_crc32;              /* IEEE CRC32 of payload region after hdr+entries */
    uint32_t header_crc32;               /* IEEE CRC32 of hdr bytes [0 .. offsetof(header_crc32)) */
} epass_theme_pack_hdr_t;

_Static_assert(sizeof(epass_theme_pack_hdr_t) == 48U, "epass_theme_pack_hdr_t must be 48 bytes");

typedef struct {
    char     filename[40];               /* Safe basename (no '/', '\\', "..") */
    uint32_t data_offset;                /* Offset from start of TPK1 blob */
    uint32_t data_size;                  /* Byte size of this file */
    uint32_t data_crc32;                 /* IEEE CRC32 of this file's bytes */
    uint32_t reserved;                   /* Must be 0 */
} epass_theme_pack_entry_t;

_Static_assert(sizeof(epass_theme_pack_entry_t) == 56U, "epass_theme_pack_entry_t must be 56 bytes");
