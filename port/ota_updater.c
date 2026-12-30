#include "ota_updater.h"
#include "bootctrl.h"
#include "plat_soc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EPASS_HOST_TEST
#include "bsp_spinand.h"
#include "bsp_wdt.h"
#include "ff.h"
#include "vfs_storage.h"
extern void epass_safe_reboot_quiesce(void);
#endif

static uint32_t s_ota_crc_tab[256];
static bool     s_ota_crc_ready = false;

static void ota_crc_init(void)
{
    if (s_ota_crc_ready) return;
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = i;
        for (int b = 0; b < 8; b++) {
            c = (c & 1U) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        }
        s_ota_crc_tab[i] = c;
    }
    s_ota_crc_ready = true;
}

static uint32_t ota_crc_update(uint32_t crc, const uint8_t *buf, size_t len)
{
    ota_crc_init();
    for (size_t i = 0; i < len; i++) {
        crc = s_ota_crc_tab[(crc ^ buf[i]) & 0xFFU] ^ (crc >> 8);
    }
    return crc;
}

static void set_err(char *buf, size_t sz, const char *msg)
{
    if (buf && sz > 0U) {
        snprintf(buf, sz, "%s", msg ? msg : "");
    }
}

#ifndef EPASS_HOST_TEST

static bool nand_read_bootctrl_bank(const spinand_info_t *info, uint32_t blk, epass_bootctrl_t *out)
{
    uint8_t buf[64];
    if (bsp_spinand_is_bad_block(blk)) return false;
    if (bsp_spinand_read_page(blk * info->pages_per_block, 0U, buf, sizeof(buf), NULL) != 0) {
        return false;
    }
    memcpy(out, buf, sizeof(*out));
    return bootctrl_is_valid(out);
}

static int nand_load_bootctrl(epass_bootctrl_t *out)
{
    const spinand_info_t *info = bsp_spinand_get_info();
    if (!info || info->page_size != 2048U) return OTA_ERR_IO;
    epass_bootctrl_t a, b;
    bool va = nand_read_bootctrl_bank(info, EPASS_NAND_BOOTCTRL_BLOCK_A, &a);
    bool vb = nand_read_bootctrl_bank(info, EPASS_NAND_BOOTCTRL_BLOCK_B, &b);
    (void)bootctrl_select(va ? &a : NULL, vb ? &b : NULL, out, NULL);
    return OTA_OK;
}

static int nand_save_bootctrl(epass_bootctrl_t *bc)
{
    const spinand_info_t *info = bsp_spinand_get_info();
    if (!info || info->page_size != 2048U) return OTA_ERR_IO;

    uint8_t *page = (uint8_t *)malloc(2048U);
    if (!page) return OTA_ERR_IO;

    int bank = bootctrl_seal_next(bc);
    uint32_t blk = (bank == 0) ? EPASS_NAND_BOOTCTRL_BLOCK_A : EPASS_NAND_BOOTCTRL_BLOCK_B;
    if (bsp_spinand_is_bad_block(blk)) {
        blk = (bank == 0) ? EPASS_NAND_BOOTCTRL_BLOCK_B : EPASS_NAND_BOOTCTRL_BLOCK_A;
        if (bsp_spinand_is_bad_block(blk)) {
            free(page);
            return OTA_ERR_NAND_WRITE;
        }
    }

    memset(page, 0xFF, 2048U);
    memcpy(page, bc, sizeof(*bc));

    bool prev_ro = bsp_spinand_is_read_only();
    bsp_spinand_set_read_only(false);
    int rc = bsp_spinand_erase_block(blk);
    if (rc == 0) {
        rc = bsp_spinand_program_page(blk * info->pages_per_block, 0U, page, 2048U);
    }
    if (rc == 0) {
        epass_bootctrl_t rb;
        if (!nand_read_bootctrl_bank(info, blk, &rb) || rb.crc32 != bc->crc32) {
            rc = -1;
        }
    }
    bsp_spinand_set_read_only(prev_ro);
    free(page);
    return (rc == 0) ? OTA_OK : OTA_ERR_NAND_WRITE;
}

static bool probe_slot_header(uint8_t slot, uint32_t soc_id, epass_fw_hdr_t *out)
{
    const spinand_info_t *info = bsp_spinand_get_info();
    if (!info || info->page_size != 2048U) return false;
    uint32_t start = (slot == 0U) ? EPASS_NAND_SLOT_A_START : EPASS_NAND_SLOT_B_START;
    uint32_t end   = start + EPASS_NAND_SLOT_NUM_BLOCKS;
    for (uint32_t blk = start; blk < end; blk++) {
        if (bsp_spinand_is_bad_block(blk)) continue;
        uint8_t buf[64];
        if (bsp_spinand_read_page(blk * info->pages_per_block, 0U, buf, sizeof(buf), NULL) != 0) {
            return false;
        }
        epass_fw_hdr_t hdr;
        memcpy(&hdr, buf, sizeof(hdr));
        if (!epfw_header_is_valid(&hdr, soc_id)) {
            return false;
        }
        if (out) *out = hdr;
        return true;
    }
    return false;
}

static bool resolve_fatfs(const char *path, char *out, size_t out_sz)
{
    if (!path || !path[0]) return false;
    if ((path[0] == '0' || path[0] == '1') && path[1] == ':') {
        snprintf(out, out_sz, "%s", path);
        return true;
    }
    return vfs_resolve_path(path, out, out_sz);
}

int ota_get_status(ota_status_t *out)
{
    if (!out) return OTA_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));

    const plat_soc_info_t *soc = plat_soc_get_info();
    const epass_boot_handoff_t *ho = plat_boot_handoff_get();
    epass_bootctrl_t bc;
    (void)nand_load_bootctrl(&bc);

    out->booted_slot    = ho ? (ho->booted_slot & 1U) : (bc.active_slot & 1U);
    out->boot_source    = ho ? ho->boot_source : EPASS_BOOT_SRC_UNKNOWN;
    out->active_slot    = bc.active_slot & 1U;
    out->confirmed_slot = bc.confirmed_slot & 1U;
    out->trial_pending  = (bc.trial_pending != 0U);
    out->tries_left     = bc.tries_left;
    out->rolled_back    = ho ? (ho->rolled_back != 0U) : false;
    out->rollback_count = bc.rollback_count;
    out->bootctrl_seq   = bc.seq;
    out->spl_load_ms    = ho ? ho->spl_load_ms : 0U;

    epass_fw_hdr_t ha, hb;
    if (probe_slot_header(0U, soc->soc_id, &ha)) {
        out->slot_a_valid = true;
        snprintf(out->slot_a_tag, sizeof(out->slot_a_tag), "%s", ha.build_tag);
    }
    if (probe_slot_header(1U, soc->soc_id, &hb)) {
        out->slot_b_valid = true;
        snprintf(out->slot_b_tag, sizeof(out->slot_b_tag), "%s", hb.build_tag);
    }
    return OTA_OK;
}

bool ota_needs_confirm(void)
{
    const epass_boot_handoff_t *ho = plat_boot_handoff_get();
    if (!ho) return false;
    if (ho->boot_source != EPASS_BOOT_SRC_NAND_A && ho->boot_source != EPASS_BOOT_SRC_NAND_B) {
        return false;
    }
    epass_bootctrl_t bc;
    if (nand_load_bootctrl(&bc) != OTA_OK) return false;
    return (bc.trial_pending != 0U) || (bc.confirmed_slot != (ho->booted_slot & 1U));
}

int ota_confirm_current_slot(void)
{
    const epass_boot_handoff_t *ho = plat_boot_handoff_get();
    if (!ho || (ho->boot_source != EPASS_BOOT_SRC_NAND_A && ho->boot_source != EPASS_BOOT_SRC_NAND_B)) {
        return OTA_OK;
    }
    epass_bootctrl_t bc;
    if (nand_load_bootctrl(&bc) != OTA_OK) return OTA_ERR_IO;
    uint8_t slot = ho->booted_slot & 1U;
    if (!bootctrl_confirm(&bc, slot)) {
        return OTA_OK;
    }
    int rc = nand_save_bootctrl(&bc);
    if (rc == OTA_OK) {
        printf("[ota] Slot %c confirmed healthy (seq=%lu)\n",
               slot == 0U ? 'A' : 'B', (unsigned long)bc.seq);
    }
    return rc;
}

int ota_inspect_file(const char *path, ota_image_info_t *out, char *err_buf, size_t err_sz)
{
    if (!path || !out) {
        set_err(err_buf, err_sz, "参数无效");
        return OTA_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    char fpath[256];
    if (!resolve_fatfs(path, fpath, sizeof(fpath))) {
        set_err(err_buf, err_sz, "无法解析更新文件路径");
        return OTA_ERR_IO;
    }

    FIL fil;
    if (f_open(&fil, fpath, FA_READ) != FR_OK) {
        set_err(err_buf, err_sz, "无法打开更新文件");
        return OTA_ERR_IO;
    }
    FSIZE_t fsz = f_size(&fil);
    uint32_t magic = 0U;
    UINT br = 0U;
    if (fsz < sizeof(epass_fw_hdr_t) || f_read(&fil, &magic, sizeof(magic), &br) != FR_OK || br != 4U) {
        f_close(&fil);
        set_err(err_buf, err_sz, "更新文件过小或读取失败");
        return OTA_ERR_BAD_FORMAT;
    }

    const plat_soc_info_t *soc = plat_soc_get_info();
    epass_fw_hdr_t fwh;
    uint32_t epfw_off = 0U;
    uint32_t epfw_sz = (uint32_t)fsz;

    if (magic == EPASS_EPU_MAGIC) {
        epass_epu_hdr_t epu;
        if (f_lseek(&fil, 0) != FR_OK || f_read(&fil, &epu, sizeof(epu), &br) != FR_OK || br != sizeof(epu)) {
            f_close(&fil);
            set_err(err_buf, err_sz, "读取 EPU 通用容器头失败");
            return OTA_ERR_BAD_FORMAT;
        }
        if (!epu_header_is_valid(&epu)) {
            f_close(&fil);
            set_err(err_buf, err_sz, "EPU 通用容器头 CRC 校验失败");
            return OTA_ERR_BAD_FORMAT;
        }
        const epass_epu_entry_t *ent = epu_find_soc_entry(&epu, soc->soc_id);
        if (!ent) {
            f_close(&fil);
            snprintf(err_buf ? err_buf : (char[1]){0}, err_buf ? err_sz : 0,
                     "通用包不含当前主控 (%s) 固件", soc->soc_name);
            return OTA_ERR_SOC_MISMATCH;
        }
        if ((uint64_t)ent->epfw_offset + (uint64_t)ent->epfw_size > (uint64_t)fsz) {
            f_close(&fil);
            set_err(err_buf, err_sz, "EPU 固件切片越界/文件不完整");
            return OTA_ERR_BAD_FORMAT;
        }
        epfw_off = ent->epfw_offset;
        epfw_sz  = ent->epfw_size;
        out->is_epu = true;
        snprintf(out->release_tag, sizeof(out->release_tag), "%s", epu.release_tag);
    } else if (magic != EPASS_FW_MAGIC) {
        f_close(&fil);
        set_err(err_buf, err_sz, "不支持的固件格式（需要 .epu 或 .epfw）");
        return OTA_ERR_BAD_FORMAT;
    }

    if (f_lseek(&fil, epfw_off) != FR_OK || f_read(&fil, &fwh, sizeof(fwh), &br) != FR_OK || br != sizeof(fwh)) {
        f_close(&fil);
        set_err(err_buf, err_sz, "读取 EPFW 固件头失败");
        return OTA_ERR_BAD_FORMAT;
    }
    f_close(&fil);

    if (!epfw_header_is_valid(&fwh, 0U)) {
        set_err(err_buf, err_sz, "EPFW 固件头损坏或版本不兼容");
        return OTA_ERR_BAD_FORMAT;
    }
    if (!epfw_header_is_valid(&fwh, soc->soc_id)) {
        snprintf(err_buf ? err_buf : (char[1]){0}, err_buf ? err_sz : 0,
                 "主控架构不匹配：镜像为 %s，本机为 %s",
                 plat_soc_name_from_id(fwh.soc_id), soc->soc_name);
        return OTA_ERR_SOC_MISMATCH;
    }
    if (fwh.payload_len > EPASS_FW_MAX_SIZE ||
        (uint64_t)epfw_off + sizeof(fwh) + (uint64_t)fwh.payload_len > (uint64_t)fsz) {
        set_err(err_buf, err_sz, "固件超出 8 MiB 分区槽位或文件被截断");
        return OTA_ERR_TOO_LARGE;
    }

    out->soc_id          = fwh.soc_id ? fwh.soc_id : soc->soc_id;
    out->epfw_offset     = epfw_off;
    out->epfw_total_size = (uint32_t)(sizeof(fwh) + fwh.payload_len);
    out->payload_len     = fwh.payload_len;
    out->payload_crc     = fwh.payload_crc;
    snprintf(out->build_tag, sizeof(out->build_tag), "%s", fwh.build_tag);
    (void)epfw_sz;
    return OTA_OK;
}

static int ota_flash_file_inner(const char *path, ota_progress_cb_t cb, void *cb_ctx,
                                char *err_buf, size_t err_sz)
{
    ota_image_info_t img;
    int rc = ota_inspect_file(path, &img, err_buf, err_sz);
    if (rc != OTA_OK) return rc;

    const spinand_info_t *info = bsp_spinand_get_info();
    if (!info || info->page_size != 2048U) {
        set_err(err_buf, err_sz, "SPI-NAND 未就绪");
        return OTA_ERR_IO;
    }

    ota_status_t st;
    (void)ota_get_status(&st);
    uint8_t target_slot = st.booted_slot ^ 1U;
    uint32_t start_blk  = (target_slot == 0U) ? EPASS_NAND_SLOT_A_START : EPASS_NAND_SLOT_B_START;
    uint32_t end_blk    = start_blk + EPASS_NAND_SLOT_NUM_BLOCKS;

    char fpath[256];
    if (!resolve_fatfs(path, fpath, sizeof(fpath))) {
        set_err(err_buf, err_sz, "无法解析更新文件路径");
        return OTA_ERR_IO;
    }

    uint8_t *buf = (uint8_t *)malloc(4096U);
    if (!buf) {
        set_err(err_buf, err_sz, "内存不足");
        return OTA_ERR_IO;
    }

    FIL fil;
    if (f_open(&fil, fpath, FA_READ) != FR_OK) {
        free(buf);
        set_err(err_buf, err_sz, "打开更新文件失败");
        return OTA_ERR_IO;
    }

    /* Phase 1 (0..25%): Pre-flash source payload CRC32 check */
    if (cb) cb(2, "校验更新包完整性...", cb_ctx);
    if (f_lseek(&fil, img.epfw_offset + sizeof(epass_fw_hdr_t)) != FR_OK) {
        f_close(&fil); free(buf);
        set_err(err_buf, err_sz, "定位更新文件失败");
        return OTA_ERR_IO;
    }
    uint32_t src_crc = 0xFFFFFFFFUL;
    uint32_t rem = img.payload_len;
    uint32_t done = 0U;
    while (rem > 0U) {
        UINT to_rd = (rem > 4096U) ? 4096U : (UINT)rem;
        UINT br = 0U;
        if (f_read(&fil, buf, to_rd, &br) != FR_OK || br != to_rd) {
            f_close(&fil); free(buf);
            set_err(err_buf, err_sz, "读取更新包失败");
            return OTA_ERR_IO;
        }
        src_crc = ota_crc_update(src_crc, buf, br);
        rem -= br;
        done += br;
        if (cb && ((done & 0x3FFFFU) == 0U || rem == 0U)) {
            int pct = 2 + (int)((uint64_t)done * 23ULL / img.payload_len);
            cb(pct, "校验更新包 CRC32...", cb_ctx);
        }
    }
    src_crc ^= 0xFFFFFFFFUL;
    if (src_crc != img.payload_crc) {
        f_close(&fil); free(buf);
        set_err(err_buf, err_sz, "更新包 CRC32 校验失败，已中止（未改写闪存）");
        return OTA_ERR_CRC_MISMATCH;
    }

    /* Quiesce background video decoder before raw SPI-NAND slot write */
    epass_safe_reboot_quiesce();
    (void)vfs_storage_sync_nand();

    /* Phase 2 (25..75%): Erase & Program INACTIVE slot (bad-block skipping) */
    if (f_lseek(&fil, img.epfw_offset) != FR_OK) {
        f_close(&fil); free(buf);
        set_err(err_buf, err_sz, "回卷更新文件失败");
        return OTA_ERR_IO;
    }

    bool prev_ro = bsp_spinand_is_read_only();
    bsp_spinand_set_read_only(false);

    uint32_t blk = start_blk;
    uint32_t page_in_blk = info->pages_per_block; /* Force initial block find+erase */
    uint32_t total = img.epfw_total_size;
    uint32_t written = 0U;
    char stg[48];
    snprintf(stg, sizeof(stg), "写入 Slot %c...", target_slot == 0U ? 'A' : 'B');
    if (cb) cb(25, stg, cb_ctx);

    while (written < total) {
        if (page_in_blk >= info->pages_per_block) {
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) {
                blk++;
            }
            if (blk >= end_blk) {
                bsp_spinand_set_read_only(prev_ro);
                f_close(&fil); free(buf);
                set_err(err_buf, err_sz, "目标槽位好块不足");
                return OTA_ERR_NAND_WRITE;
            }
            if (bsp_spinand_erase_block(blk) != 0) {
                bsp_spinand_set_read_only(prev_ro);
                f_close(&fil); free(buf);
                set_err(err_buf, err_sz, "擦除目标槽位块失败");
                return OTA_ERR_NAND_WRITE;
            }
            page_in_blk = 0U;
        }

        uint32_t chunk = total - written;
        if (chunk > 2048U) chunk = 2048U;
        memset(buf, 0xFF, 2048U);
        UINT br = 0U;
        if (f_read(&fil, buf, (UINT)chunk, &br) != FR_OK || br != chunk) {
            bsp_spinand_set_read_only(prev_ro);
            f_close(&fil); free(buf);
            set_err(err_buf, err_sz, "读取更新文件页失败");
            return OTA_ERR_IO;
        }

        uint32_t phys_page = blk * info->pages_per_block + page_in_blk;
        if (bsp_spinand_program_page(phys_page, 0U, buf, 2048U) != 0) {
            bsp_spinand_set_read_only(prev_ro);
            f_close(&fil); free(buf);
            set_err(err_buf, err_sz, "SPI-NAND 编程页失败");
            return OTA_ERR_NAND_WRITE;
        }

        written += chunk;
        page_in_blk++;
        if (page_in_blk >= info->pages_per_block) {
            blk++;
        }
        if (cb && ((written & 0x1FFFFU) == 0U || written == total)) {
            int pct = 25 + (int)((uint64_t)written * 50ULL / total);
            cb(pct, stg, cb_ctx);
        }
    }
    bsp_spinand_set_read_only(prev_ro);
    f_close(&fil);

    /* Phase 3 (75..98%): Full NAND readback CRC32 verification (exact SPL path!) */
    snprintf(stg, sizeof(stg), "回读校验 Slot %c...", target_slot == 0U ? 'A' : 'B');
    if (cb) cb(75, stg, cb_ctx);

    blk = start_blk;
    while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
    if (blk >= end_blk) {
        free(buf);
        set_err(err_buf, err_sz, "回读校验失败：找不到目标槽位起始块");
        return OTA_ERR_VERIFY;
    }

    uint32_t rb_crc = 0xFFFFFFFFUL;
    uint32_t verified = 0U;
    page_in_blk = 0U;
    while (verified < total) {
        if (page_in_blk >= info->pages_per_block) {
            page_in_blk = 0U;
            blk++;
            while (blk < end_blk && bsp_spinand_is_bad_block(blk)) blk++;
            if (blk >= end_blk) {
                free(buf);
                set_err(err_buf, err_sz, "回读校验截断");
                return OTA_ERR_VERIFY;
            }
        }
        uint32_t phys_page = blk * info->pages_per_block + page_in_blk;
        if (bsp_spinand_read_page(phys_page, 0U, buf, 2048U, NULL) != 0) {
            free(buf);
            set_err(err_buf, err_sz, "回读目标槽位页失败");
            return OTA_ERR_VERIFY;
        }
        uint32_t chunk = total - verified;
        if (chunk > 2048U) chunk = 2048U;

        if (verified == 0U) {
            epass_fw_hdr_t rbh;
            memcpy(&rbh, buf, sizeof(rbh));
            if (!epfw_header_is_valid(&rbh, plat_soc_get_info()->soc_id) ||
                rbh.payload_crc != img.payload_crc) {
                free(buf);
                set_err(err_buf, err_sz, "回读 EPFW 头部校验不匹配");
                return OTA_ERR_VERIFY;
            }
            if (chunk > sizeof(epass_fw_hdr_t)) {
                rb_crc = ota_crc_update(rb_crc, buf + sizeof(epass_fw_hdr_t),
                                        chunk - sizeof(epass_fw_hdr_t));
            }
        } else {
            rb_crc = ota_crc_update(rb_crc, buf, chunk);
        }
        verified += chunk;
        page_in_blk++;
        if (cb && ((verified & 0x3FFFFU) == 0U || verified == total)) {
            int pct = 75 + (int)((uint64_t)verified * 23ULL / total);
            cb(pct, stg, cb_ctx);
        }
    }
    free(buf);

    rb_crc ^= 0xFFFFFFFFUL;
    if (rb_crc != img.payload_crc) {
        set_err(err_buf, err_sz, "SPI-NAND 回读 CRC32 不一致，未切换引导槽");
        return OTA_ERR_VERIFY;
    }

    /* Phase 4 (98..100%): Arm A/B bootctrl trial boot */
    if (cb) cb(99, "更新 A/B 引导元数据...", cb_ctx);
    epass_bootctrl_t bc;
    (void)nand_load_bootctrl(&bc);
    bc.confirmed_slot = st.booted_slot & 1U;
    bootctrl_prepare_trial(&bc, target_slot, EPASS_BOOTCTRL_DEFAULT_TRIES, img.payload_crc);
    bootctrl_request_skip_bl_key(&bc);
    if (nand_save_bootctrl(&bc) != OTA_OK) {
        set_err(err_buf, err_sz, "写入 bootctrl 元数据失败");
        return OTA_ERR_NAND_WRITE;
    }

    printf("[ota] Flashed & verified Slot %c (%lu B, tag=%s, crc=0x%08lx) -> armed %u trial boots\n",
           target_slot == 0U ? 'A' : 'B',
           (unsigned long)img.payload_len, img.build_tag,
           (unsigned long)img.payload_crc, (unsigned)bc.tries_left);
    if (cb) cb(100, "更新完成，准备重启...", cb_ctx);
    return OTA_OK;
}

int ota_flash_file(const char *path, ota_progress_cb_t cb, void *cb_ctx,
                   char *err_buf, size_t err_sz)
{
    bsp_wdt_suspend();
    int rc = ota_flash_file_inner(path, cb, cb_ctx, err_buf, err_sz);
    bsp_wdt_resume();
    return rc;
}

int ota_request_rollback(char *err_buf, size_t err_sz)
{
    ota_status_t st;
    (void)ota_get_status(&st);
    uint8_t other = st.booted_slot ^ 1U;
    bool other_ok = (other == 0U) ? st.slot_a_valid : st.slot_b_valid;
    if (!other_ok) {
        set_err(err_buf, err_sz, "另一分区槽位无有效固件，无法回滚");
        return OTA_ERR_NO_BACKUP;
    }
    epass_bootctrl_t bc;
    (void)nand_load_bootctrl(&bc);
    bc.active_slot = other;
    bc.confirmed_slot = other;
    bc.trial_pending = 0U;
    bc.tries_left = 0U;
    bootctrl_request_skip_bl_key(&bc);
    if (nand_save_bootctrl(&bc) != OTA_OK) {
        set_err(err_buf, err_sz, "写入 bootctrl 失败");
        return OTA_ERR_NAND_WRITE;
    }
    printf("[ota] Manual rollback armed -> Slot %c (seq=%lu)\n",
           other == 0U ? 'A' : 'B', (unsigned long)bc.seq);
    return OTA_OK;
}

int ota_request_bootloader(void)
{
    epass_bootctrl_t bc;
    (void)nand_load_bootctrl(&bc);
    bootctrl_request_bootloader(&bc);
    int rc = nand_save_bootctrl(&bc);
    if (rc == OTA_OK) {
        printf("[ota] One-shot Bootloader entry armed (seq=%lu)\n", (unsigned long)bc.seq);
    }
    return rc;
}

#endif /* !EPASS_HOST_TEST */
