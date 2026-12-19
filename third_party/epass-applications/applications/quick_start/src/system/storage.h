#pragma once

#include <stdbool.h>
#include <stddef.h>

/* ---- 纯解析, 无 IO (单测覆盖) ---- */

/* /proc/mtd 里按 label 找分区, 命中则填 mtd 编号。
 * 用 label 而不是固定编号: 分区表增删时编号会整体挪位 */
bool storage_parse_mtd_label(const char *proc_mtd, const char *label,
                             int *index_out);

/* /sys/block/<dev>/size 内容 (512B 扇区数, 10 进制文本) → 字节 */
bool storage_parse_block_sectors(const char *text, unsigned long long *bytes_out);

/* 字节 → 人类可读, 按 SD 卡标称的 10 进制单位 ("14.8 GB" / "512 MB") */
void storage_format_size(unsigned long long bytes, char *buf, size_t size);

/* dmesg 文本 → "Winbond/128MB" (厂商来自 "X SPI NAND was found", 容量来自 "N MiB,") */
bool storage_parse_nand_dmesg(const char *dmesg, char *out, size_t out_size);

/* ---- 带 IO 的封装 ---- */

typedef struct {
    bool nand_present;              /* rootfs 分区存在 (NAND 已探到并分区) */
    char nand_name[40];             /* dmesg 提取的 "厂商/容量", 空则未解析到 */
    bool ubi_ok;                   /* 成功读到 UBI 统计 */
    int  ubi_bad;                  /* 已知坏块 (bad_peb_count), 各分区之和 */
    int  ubi_reserved;             /* 还可容纳的坏块 (reserved_for_bad), 各分区之和 */
    bool sd_present;
    unsigned long long sd_bytes;   /* SD 设备总大小 */
} storage_info_t;

/* 探测当前存储. NAND 上 rootfs 与 data 是两个独立 UBI 设备, 但对用户就是一块
 * 系统盘, 坏块数按整颗合计上报。已 attach 的直接读 sysfs; SD 启动时 UBI 没挂,
 * 临时 UBI_IOCATT 挂上读完再 UBI_IOCDET 卸下 (读完即走, 不留痕)。 */
void storage_probe(storage_info_t *out);
