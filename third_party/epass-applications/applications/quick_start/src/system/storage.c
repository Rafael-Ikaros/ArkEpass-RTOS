#define _POSIX_C_SOURCE 200809L

#include "storage.h"

#include <fcntl.h>
#include <mtd/ubi-user.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <unistd.h>

#ifndef SYSLOG_ACTION_READ_ALL
#define SYSLOG_ACTION_READ_ALL 3
#endif

/* NAND 上组成"系统盘"的两个 UBI 分区 (cmdline: ubi.mtd=rootfs ubi.mtd=data)。
 * data 是系统的可写层, 容量占大头, 坏块要跟 rootfs 一起算才是整颗的健康度 */
#define MTD_LABEL_ROOTFS "rootfs"
#define MTD_LABEL_DATA   "data"
#define SD_BLOCK         "mmcblk0"

bool storage_parse_mtd_label(const char *proc_mtd, const char *label,
                             int *index_out)
{
    if(!proc_mtd || !label) return false;
    size_t llen = strlen(label);

    for(const char *p = proc_mtd; p; p = strchr(p, '\n')) {
        if(*p == '\n') p++;
        int index = 0;
        if(sscanf(p, "mtd%d:", &index) != 1) continue;

        const char *eol = strchr(p, '\n');
        const char *quote = strchr(p, '"');
        if(!quote || (eol && quote > eol)) continue;
        quote++;
        if(strncmp(quote, label, llen) != 0 || quote[llen] != '"') continue;

        if(index_out) *index_out = index;
        return true;
    }
    return false;
}

bool storage_parse_block_sectors(const char *text, unsigned long long *bytes_out)
{
    if(!text) return false;
    char *end = NULL;
    unsigned long long sectors = strtoull(text, &end, 10);
    if(end == text || sectors == 0) return false;
    if(bytes_out) *bytes_out = sectors * 512ULL;
    return true;
}

void storage_format_size(unsigned long long bytes, char *buf, size_t size)
{
    if(bytes >= 1000ULL * 1000 * 1000) {
        unsigned long long tenths = (bytes + 50000000ULL) / 100000000ULL;
        snprintf(buf, size, "%llu.%llu GB", tenths / 10, tenths % 10);
    } else {
        snprintf(buf, size, "%llu MB", (bytes + 500000ULL) / 1000000ULL);
    }
}

bool storage_parse_nand_dmesg(const char *dmesg, char *out, size_t out_size)
{
    if(!dmesg || !out || out_size == 0) return false;
    out[0] = '\0';

    const char *found = strstr(dmesg, "SPI NAND was found");
    if(!found) return false;

    const char *vend_end = found;
    while(vend_end > dmesg && (vend_end[-1] == ' ' || vend_end[-1] == '\t'))
        vend_end--;
    const char *vend_start = vend_end;
    while(vend_start > dmesg && vend_start[-1] != ' ' && vend_start[-1] != '\t' &&
          vend_start[-1] != ':' && vend_start[-1] != '\n')
        vend_start--;
    size_t vlen = (size_t)(vend_end - vend_start);
    if(vlen == 0 || vlen >= 32) return false;

    unsigned mib = 0;
    bool got_size = false;
    for(const char *p = dmesg; (p = strstr(p, " MiB,")) != NULL; p++) {
        const char *q = p;
        while(q > dmesg && q[-1] >= '0' && q[-1] <= '9') q--;
        if(q < p && sscanf(q, "%u MiB,", &mib) == 1 && mib > 0) {
            got_size = true;
            break;
        }
    }
    if(!got_size) return false;

    char vendor[32];
    memcpy(vendor, vend_start, vlen);
    vendor[vlen] = '\0';
    snprintf(out, out_size, "%s/%uMB", vendor, mib);
    return true;
}

/* 读内核环缓; 失败时回退 popen(dmesg) */
static bool read_dmesg(char *buf, size_t size)
{
    int n = klogctl(SYSLOG_ACTION_READ_ALL, buf, (int)size - 1);
    if(n >= 0) {
        buf[n] = '\0';
        return true;
    }

    FILE *fp = popen("dmesg 2>/dev/null", "r");
    if(!fp) return false;
    size_t off = 0;
    while(off + 1 < size) {
        size_t r = fread(buf + off, 1, size - 1 - off, fp);
        if(r == 0) break;
        off += r;
    }
    pclose(fp);
    buf[off] = '\0';
    return off > 0;
}

static bool read_text_file(const char *path, char *buf, size_t size)
{
    FILE *fp = fopen(path, "r");
    if(!fp) return false;
    size_t n = fread(buf, 1, size - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    return n > 0;
}

static bool read_sysfs_int(const char *path, int *out)
{
    char buf[32];
    if(!read_text_file(path, buf, sizeof(buf))) return false;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if(end == buf) return false;
    *out = (int)v;
    return true;
}

/* 从已挂载的 ubi<dev> 读坏块统计 */
static bool read_ubi_stats(int dev, int *bad, int *reserved)
{
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/ubi/ubi%d/bad_peb_count", dev);
    if(!read_sysfs_int(path, bad)) return false;
    snprintf(path, sizeof(path), "/sys/class/ubi/ubi%d/reserved_for_bad", dev);
    return read_sysfs_int(path, reserved);
}

/* 找 mtd<index> 对应的已挂载 ubi 设备号, 没有返回 -1 */
static int find_attached_ubi(int mtd_index)
{
    for(int dev = 0; dev < 4; dev++) {
        char path[64];
        snprintf(path, sizeof(path), "/sys/class/ubi/ubi%d/mtd_num", dev);
        int num = 0;
        if(read_sysfs_int(path, &num) && num == mtd_index) return dev;
    }
    return -1;
}

/* SD 启动没挂 UBI: 临时挂上读完即卸 */
static bool read_ubi_via_attach(int mtd_index, int *bad, int *reserved)
{
    int fd = open("/dev/ubi_ctrl", O_RDONLY);
    if(fd < 0) return false;

    struct ubi_attach_req req;
    memset(&req, 0, sizeof(req));
    req.ubi_num = UBI_DEV_NUM_AUTO;
    req.mtd_num = mtd_index;
    req.vid_hdr_offset = 0;
    req.max_beb_per1024 = 0; /* 用默认预留策略 */

    /* 成功时返回 0, 内核把分配到的设备号 put_user 写回 req.ubi_num */
    if(ioctl(fd, UBI_IOCATT, &req) < 0 || req.ubi_num < 0) {
        close(fd);
        return false;
    }
    int dev = req.ubi_num;

    bool ok = read_ubi_stats(dev, bad, reserved);

    int32_t d = dev;
    ioctl(fd, UBI_IOCDET, &d);
    close(fd);
    return ok;
}

/* 一个 mtd 分区的坏块统计: 已挂着就读 sysfs, 没挂就临时挂 */
static bool probe_ubi_partition(int mtd_index, int *bad, int *reserved)
{
    int dev = find_attached_ubi(mtd_index);
    if(dev >= 0) return read_ubi_stats(dev, bad, reserved);
    return read_ubi_via_attach(mtd_index, bad, reserved);
}

void storage_probe(storage_info_t *out)
{
    memset(out, 0, sizeof(*out));

    int rootfs_mtd = -1;
    int data_mtd = -1;
    char mtd[1024];
    if(read_text_file("/proc/mtd", mtd, sizeof(mtd))) {
        storage_parse_mtd_label(mtd, MTD_LABEL_ROOTFS, &rootfs_mtd);
        storage_parse_mtd_label(mtd, MTD_LABEL_DATA, &data_mtd);
    }
    out->nand_present = rootfs_mtd >= 0;

    {
        char dmesg[65536];
        if(read_dmesg(dmesg, sizeof(dmesg)))
            storage_parse_nand_dmesg(dmesg, out->nand_name, sizeof(out->nand_name));
    }

    if(out->nand_present) {
        /* 两个分区分别统计后相加。data 在首次刷机前还没建 UBI, 挂不上就当它
         * 不存在, 不能因此把整个 NAND 判成读取失败 */
        int bad = 0, reserved = 0;
        if(probe_ubi_partition(rootfs_mtd, &bad, &reserved)) {
            out->ubi_ok = true;
            out->ubi_bad += bad;
            out->ubi_reserved += reserved;
        }
        if(data_mtd >= 0 && probe_ubi_partition(data_mtd, &bad, &reserved)) {
            out->ubi_ok = true;
            out->ubi_bad += bad;
            out->ubi_reserved += reserved;
        }
    }

    char size[32];
    if(read_text_file("/sys/block/" SD_BLOCK "/size", size, sizeof(size)))
        out->sd_present = storage_parse_block_sectors(size, &out->sd_bytes);
}
