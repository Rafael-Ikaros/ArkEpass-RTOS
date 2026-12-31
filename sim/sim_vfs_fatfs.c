#define _GNU_SOURCE
/* Disambiguate POSIX DIR from FatFS DIR */
#define DIR posix_DIR
#include <dirent.h>
#undef DIR

#include "ff.h"
#include "romfs_assets.h"
#include "sim_internal.h"
#include "syscfg.h"
#include "vfs_storage.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Real glibc functions (via -Wl,--wrap=...) */
extern FILE      *__real_fopen(const char *path, const char *mode);
extern int        __real_open(const char *path, int flags, ...);
extern int        __real_open64(const char *path, int flags, ...);
extern posix_DIR *__real_opendir(const char *name);
extern int        __real_stat(const char *path, struct stat *buf);
extern int        __real_access(const char *path, int mode);

static char s_nand_dir[512] = "build-sim/sim_nand";
static char s_sd_dir[512]   = "build-sim/sim_sd";
static syscfg_data_t s_syscfg;
static bool s_syscfg_loaded = false;

static void mkdir_p(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    if (len == 0U) return;
    if (tmp[len - 1U] == '/') tmp[len - 1U] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    (void)mkdir(tmp, 0755);
}

static bool sync_file_if_changed(const char *src, const char *dst)
{
    struct stat st_src, st_dst;
    if (__real_stat(src, &st_src) != 0) return false;
    if (__real_stat(dst, &st_dst) == 0 &&
        st_dst.st_size == st_src.st_size &&
        st_dst.st_mtime >= st_src.st_mtime &&
        st_dst.st_size > 0) {
        return true;
    }
    FILE *in = __real_fopen(src, "rb");
    if (!in) return false;
    FILE *out = __real_fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return false;
    }
    uint8_t buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0U) {
        (void)fwrite(buf, 1, n, out);
    }
    fclose(out);
    fclose(in);
    return true;
}

static void sync_theme_packs(const char *repo_root)
{
    static const char *const k_themes[7] = { "rhine", "prts", "endfield", "starrail", "zzz", "genshin", "eva" };
    static const char *const k_files[8] = {
        "epconfig.json", "theme.json", "intro.jpg", "easter_egg.jpg",
        "boot_logo.png", "intro.mp4", "quick_intro.mp4", "loop.mp4"
    };
    for (int i = 0; i < 7; i++) {
        char dst_dir[600];
        snprintf(dst_dir, sizeof(dst_dir), "%s/themes/%s", s_nand_dir, k_themes[i]);
        mkdir_p(dst_dir);
        for (int j = 0; j < 8; j++) {
            char src[640], dst[640];
            snprintf(src, sizeof(src), "%s/assets/theme_packs/%s/%s", repo_root, k_themes[i], k_files[j]);
            snprintf(dst, sizeof(dst), "%s/%s", dst_dir, k_files[j]);
            (void)sync_file_if_changed(src, dst);
        }
        if (strcmp(k_themes[i], "prts") == 0) {
            char src_g[640], dst_g[640];
            snprintf(src_g, sizeof(src_g), "%s/assets/theme_packs/prts/pr_glitch.jpg", repo_root);
            snprintf(dst_g, sizeof(dst_g), "%s/pr_glitch.jpg", dst_dir);
            (void)sync_file_if_changed(src_g, dst_g);
        }
    }
}

static bool has_prefix(const char *s, const char *p, const char **rest)
{
    size_t n = strlen(p);
    if (strncmp(s, p, n) == 0) {
        if (rest) *rest = s + n;
        return true;
    }
    return false;
}

bool sim_vfs_map_host_path(const char *logical_path, char *out_host, size_t out_sz)
{
    if (!logical_path || !out_host || out_sz < 4U) return false;
    const char *p = logical_path;
    if (p[0] == 'A' && p[1] == ':') p += 2;

    const char *rest = NULL;
    if (has_prefix(p, "1:/", &rest)) {
        snprintf(out_host, out_sz, "%s/%s", s_nand_dir, rest);
        return true;
    }
    if (strcmp(p, "1:") == 0) {
        snprintf(out_host, out_sz, "%s", s_nand_dir);
        return true;
    }
    if (has_prefix(p, "0:/", &rest)) {
        snprintf(out_host, out_sz, "%s/%s", s_sd_dir, rest);
        return true;
    }
    if (strcmp(p, "0:") == 0) {
        snprintf(out_host, out_sz, "%s", s_sd_dir);
        return true;
    }
    if (has_prefix(p, "/mnt/epass-data/", &rest)) {
        snprintf(out_host, out_sz, "%s/%s", s_nand_dir, rest);
        return true;
    }
    if (strcmp(p, "/mnt/epass-data") == 0) {
        snprintf(out_host, out_sz, "%s", s_nand_dir);
        return true;
    }
    if (has_prefix(p, "/sd/", &rest)) {
        snprintf(out_host, out_sz, "%s/%s", s_sd_dir, rest);
        return true;
    }
    if (strcmp(p, "/sd") == 0) {
        snprintf(out_host, out_sz, "%s", s_sd_dir);
        return true;
    }
    return false;
}

/* ---- Linker --wrap POSIX interceptors (ONLY /root, /usr/share/fonts/epass, /mnt/epass-data, /sd) ---- */

static bool is_romfs_path(const char *p)
{
    if (!p) return false;
    return has_prefix(p, "/root/res/", NULL) ||
           strcmp(p, "/root/res") == 0 ||
           has_prefix(p, "/root/apps/", NULL) ||
           strcmp(p, "/root/apps") == 0 ||
           has_prefix(p, "/usr/share/fonts/epass/", NULL) ||
           has_prefix(p, "/lib/firmware/xr819/", NULL);
}

static int open_romfs_memfd(const romfs_entry_t *e)
{
    int fd = memfd_create("romfs", MFD_CLOEXEC);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < e->size) {
        ssize_t w = write(fd, e->data + off, e->size - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    (void)lseek(fd, 0, SEEK_SET);
    return fd;
}

FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (path && is_romfs_path(path)) {
        const romfs_entry_t *e = romfs_assets_find(path);
        if (!e) { errno = ENOENT; return NULL; }
        return fmemopen((void *)e->data, e->size, "rb");
    }
    char mapped[640];
    if (path && sim_vfs_map_host_path(path, mapped, sizeof(mapped))) {
        return __real_fopen(mapped, mode);
    }
    return __real_fopen(path, mode);
}

int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0644;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (path && is_romfs_path(path)) {
        const romfs_entry_t *e = romfs_assets_find(path);
        if (!e) { errno = ENOENT; return -1; }
        return open_romfs_memfd(e);
    }
    char mapped[640];
    if (path && sim_vfs_map_host_path(path, mapped, sizeof(mapped))) {
        return __real_open(mapped, flags, mode);
    }
    return __real_open(path, flags, mode);
}

int __wrap_open64(const char *path, int flags, ...)
{
    mode_t mode = 0644;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    if (path && is_romfs_path(path)) {
        const romfs_entry_t *e = romfs_assets_find(path);
        if (!e) { errno = ENOENT; return -1; }
        return open_romfs_memfd(e);
    }
    char mapped[640];
    if (path && sim_vfs_map_host_path(path, mapped, sizeof(mapped))) {
        return __real_open64(mapped, flags, mode);
    }
    return __real_open64(path, flags, mode);
}

posix_DIR *__wrap_opendir(const char *name)
{
    char mapped[640];
    if (name && sim_vfs_map_host_path(name, mapped, sizeof(mapped))) {
        return __real_opendir(mapped);
    }
    return __real_opendir(name);
}

int __wrap_stat(const char *path, struct stat *buf)
{
    if (path && is_romfs_path(path)) {
        const romfs_entry_t *e = romfs_assets_find(path);
        if (e) {
            if (buf) {
                memset(buf, 0, sizeof(*buf));
                buf->st_mode = S_IFREG | 0444;
                buf->st_size = (off_t)e->size;
            }
            return 0;
        }
        if (romfs_assets_has_dir(path)) {
            if (buf) {
                memset(buf, 0, sizeof(*buf));
                buf->st_mode = S_IFDIR | 0555;
            }
            return 0;
        }
        errno = ENOENT;
        return -1;
    }
    char mapped[640];
    if (path && sim_vfs_map_host_path(path, mapped, sizeof(mapped))) {
        return __real_stat(mapped, buf);
    }
    return __real_stat(path, buf);
}

int __wrap_access(const char *path, int mode)
{
    if (path && is_romfs_path(path)) {
        return (romfs_assets_find(path) || romfs_assets_has_dir(path)) ? 0 : -1;
    }
    char mapped[640];
    if (path && sim_vfs_map_host_path(path, mapped, sizeof(mapped))) {
        return __real_access(mapped, mode);
    }
    return __real_access(path, mode);
}

/* ---- FatFS implementation mapped onto host directories ---- */

typedef struct {
    FILE  *fp;
    size_t sz;
} sim_fil_t;

typedef struct {
    posix_DIR *dp;
    char       base[512];
} sim_dir_t;

static sim_fil_t *fil_get(FIL *fp) { return fp ? (sim_fil_t *)(uintptr_t)fp->obj.fs : NULL; }
static void fil_set(FIL *fp, sim_fil_t *s) { if (fp) fp->obj.fs = (FATFS *)(uintptr_t)s; }

FRESULT f_open(FIL *fp, const TCHAR *path, BYTE mode)
{
    if (!fp || !path) return FR_INVALID_PARAMETER;
    memset(fp, 0, sizeof(*fp));
    char host[640];
    if (!sim_vfs_map_host_path(path, host, sizeof(host))) return FR_NO_PATH;

    const char *fmode = "rb";
    if ((mode & FA_CREATE_ALWAYS) || (mode & FA_CREATE_NEW)) {
        fmode = (mode & FA_READ) ? "w+b" : "wb";
    } else if (mode & FA_WRITE) {
        fmode = (mode & FA_OPEN_ALWAYS) ? "a+b" : "r+b";
    }
    FILE *f = __real_fopen(host, fmode);
    if (!f && (mode & FA_OPEN_ALWAYS)) {
        f = __real_fopen(host, "w+b");
    }
    if (!f) return FR_NO_FILE;
    if (mode & FA_OPEN_ALWAYS) fseek(f, 0, SEEK_SET);

    struct stat st;
    size_t sz = (__real_stat(host, &st) == 0) ? (size_t)st.st_size : 0U;
    sim_fil_t *sf = (sim_fil_t *)calloc(1, sizeof(*sf));
    sf->fp = f;
    sf->sz = sz;
    fil_set(fp, sf);
    fp->obj.objsize = (FSIZE_t)sz;
    fp->fptr = 0;
    return FR_OK;
}

FRESULT f_close(FIL *fp)
{
    sim_fil_t *sf = fil_get(fp);
    if (!sf) return FR_OK;
    if (sf->fp) fclose(sf->fp);
    free(sf);
    fil_set(fp, NULL);
    return FR_OK;
}

FRESULT f_read(FIL *fp, void *buff, UINT btr, UINT *br)
{
    if (br) *br = 0;
    sim_fil_t *sf = fil_get(fp);
    if (!sf || !sf->fp || !buff) return FR_INVALID_OBJECT;
    size_t n = fread(buff, 1, btr, sf->fp);
    fp->fptr = (FSIZE_t)ftell(sf->fp);
    if (br) *br = (UINT)n;
    return FR_OK;
}

FRESULT f_write(FIL *fp, const void *buff, UINT btw, UINT *bw)
{
    if (bw) *bw = 0;
    sim_fil_t *sf = fil_get(fp);
    if (!sf || !sf->fp || !buff) return FR_INVALID_OBJECT;
    size_t n = fwrite(buff, 1, btw, sf->fp);
    long pos = ftell(sf->fp);
    fp->fptr = (FSIZE_t)pos;
    if ((size_t)pos > sf->sz) {
        sf->sz = (size_t)pos;
        fp->obj.objsize = (FSIZE_t)sf->sz;
    }
    if (bw) *bw = (UINT)n;
    return FR_OK;
}

FRESULT f_lseek(FIL *fp, FSIZE_t ofs)
{
    sim_fil_t *sf = fil_get(fp);
    if (!sf || !sf->fp) return FR_INVALID_OBJECT;
    if (fseek(sf->fp, (long)ofs, SEEK_SET) != 0) return FR_DISK_ERR;
    fp->fptr = ofs;
    return FR_OK;
}

FRESULT f_sync(FIL *fp)
{
    sim_fil_t *sf = fil_get(fp);
    if (sf && sf->fp) fflush(sf->fp);
    return FR_OK;
}

FRESULT f_truncate(FIL *fp)
{
    sim_fil_t *sf = fil_get(fp);
    if (!sf || !sf->fp) return FR_INVALID_OBJECT;
    fflush(sf->fp);
    (void)ftruncate(fileno(sf->fp), (off_t)fp->fptr);
    sf->sz = (size_t)fp->fptr;
    fp->obj.objsize = fp->fptr;
    return FR_OK;
}

FRESULT f_opendir(DIR *dp, const TCHAR *path)
{
    if (!dp || !path) return FR_INVALID_PARAMETER;
    memset(dp, 0, sizeof(*dp));
    char host[640];
    if (!sim_vfs_map_host_path(path, host, sizeof(host))) return FR_NO_PATH;
    posix_DIR *d = __real_opendir(host);
    if (!d) return FR_NO_PATH;
    sim_dir_t *sd = (sim_dir_t *)calloc(1, sizeof(*sd));
    sd->dp = d;
    snprintf(sd->base, sizeof(sd->base), "%s", host);
    dp->obj.fs = (FATFS *)(uintptr_t)sd;
    return FR_OK;
}

FRESULT f_closedir(DIR *dp)
{
    if (!dp) return FR_OK;
    sim_dir_t *sd = (sim_dir_t *)(uintptr_t)dp->obj.fs;
    if (sd) {
        if (sd->dp) closedir(sd->dp);
        free(sd);
        dp->obj.fs = NULL;
    }
    return FR_OK;
}

FRESULT f_readdir(DIR *dp, FILINFO *fno)
{
    if (!dp || !fno) return FR_INVALID_PARAMETER;
    memset(fno, 0, sizeof(*fno));
    sim_dir_t *sd = (sim_dir_t *)(uintptr_t)dp->obj.fs;
    if (!sd || !sd->dp) return FR_INVALID_OBJECT;
    struct dirent *de;
    while ((de = readdir(sd->dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        snprintf(fno->fname, sizeof(fno->fname), "%s", de->d_name);
        char full[768];
        snprintf(full, sizeof(full), "%s/%s", sd->base, de->d_name);
        struct stat st;
        if (__real_stat(full, &st) == 0) {
            fno->fsize = (FSIZE_t)st.st_size;
            fno->fattrib = S_ISDIR(st.st_mode) ? AM_DIR : AM_ARC;
        }
        return FR_OK;
    }
    fno->fname[0] = '\0';
    return FR_OK;
}

FRESULT f_stat(const TCHAR *path, FILINFO *fno)
{
    char host[640];
    if (!path || !sim_vfs_map_host_path(path, host, sizeof(host))) return FR_NO_PATH;
    struct stat st;
    if (__real_stat(host, &st) != 0) return FR_NO_FILE;
    if (fno) {
        memset(fno, 0, sizeof(*fno));
        fno->fsize = (FSIZE_t)st.st_size;
        fno->fattrib = S_ISDIR(st.st_mode) ? AM_DIR : AM_ARC;
        const char *base = strrchr(host, '/');
        snprintf(fno->fname, sizeof(fno->fname), "%s", base ? base + 1 : host);
    }
    return FR_OK;
}

FRESULT f_mkdir(const TCHAR *path)
{
    char host[640];
    if (!path || !sim_vfs_map_host_path(path, host, sizeof(host))) return FR_NO_PATH;
    mkdir_p(host);
    return FR_OK;
}

FRESULT f_unlink(const TCHAR *path)
{
    char host[640];
    if (!path || !sim_vfs_map_host_path(path, host, sizeof(host))) return FR_NO_PATH;
    if (unlink(host) == 0 || rmdir(host) == 0) return FR_OK;
    return FR_NO_FILE;
}

FRESULT f_rename(const TCHAR *path_old, const TCHAR *path_new)
{
    char ho[640], hn[640];
    if (!sim_vfs_map_host_path(path_old, ho, sizeof(ho)) ||
        !sim_vfs_map_host_path(path_new, hn, sizeof(hn))) return FR_NO_PATH;
    return (rename(ho, hn) == 0) ? FR_OK : FR_DENIED;
}

FRESULT f_getfree(const TCHAR *path, DWORD *nclst, FATFS **fatfs)
{
    (void)path;
    static FATFS s_dummy_fs = { .csize = 8, .n_fatent = 16384 };
    if (nclst) *nclst = 12000;
    if (fatfs) *fatfs = &s_dummy_fs;
    return FR_OK;
}

FRESULT f_mount(FATFS *fs, const TCHAR *path, BYTE opt) { (void)fs; (void)path; (void)opt; return FR_OK; }
FRESULT f_mkfs(const TCHAR *path, const MKFS_PARM *opt, void *work, UINT len) { (void)path; (void)opt; (void)work; (void)len; return FR_OK; }
FRESULT f_setlabel(const TCHAR *label) { (void)label; return FR_OK; }

/* ---- syscfg backend & vfs_storage.h implementation ---- */

static int sim_syscfg_read(void *ctx, int slot, void *buf, size_t len)
{
    (void)ctx;
    char p[600];
    memset(buf, 0, len);
    snprintf(p, sizeof(p), "%s/.epass/syscfg_%c.bin", s_nand_dir, slot ? 'b' : 'a');
    FILE *f = __real_fopen(p, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, len, f);
    fclose(f);
    return (n == len || n == SYSCFG_V1_WIFI_SIZE || n == SYSCFG_V1_BASE_SIZE) ? 0 : -1;
}

static int sim_syscfg_write(void *ctx, int slot, const void *buf, size_t len)
{
    (void)ctx;
    char d[600], p[600];
    snprintf(d, sizeof(d), "%s/.epass", s_nand_dir);
    mkdir_p(d);
    snprintf(p, sizeof(p), "%s/.epass/syscfg_%c.bin", s_nand_dir, slot ? 'b' : 'a');
    FILE *f = __real_fopen(p, "wb");
    if (!f) return -1;
    size_t n = fwrite(buf, 1, len, f);
    fclose(f);
    return (n == len) ? 0 : -1;
}

int sim_vfs_setup(const char *nand_dir, const char *sd_dir, const char *repo_root)
{
    if (nand_dir && nand_dir[0]) snprintf(s_nand_dir, sizeof(s_nand_dir), "%s", nand_dir);
    if (sd_dir && sd_dir[0])     snprintf(s_sd_dir, sizeof(s_sd_dir), "%s", sd_dir);
    mkdir_p(s_nand_dir);
    mkdir_p(s_sd_dir);

    char sub[600];
    const char *dirs[] = { ".epass", "assets", "apps", "dispimg", "themes", "boot-animation", "fido", "log" };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(sub, sizeof(sub), "%s/%s", s_nand_dir, dirs[i]);
        mkdir_p(sub);
    }
    if (repo_root && repo_root[0]) {
        sync_theme_packs(repo_root);
    }

    syscfg_backend_t be = { .read_slot = sim_syscfg_read, .write_slot = sim_syscfg_write, .ctx = NULL };
    if (syscfg_load(&be, &s_syscfg) != 0) {
        syscfg_defaults(&s_syscfg);
        s_syscfg.board_rev = EPASS_BOARD_REV_0_6;
        s_syscfg.screen_type = EPASS_SCREEN_HG4274;
        s_syscfg.hw_configured = 1U;
        s_syscfg.onboarding_done = 1U;
        s_syscfg.first_boot_anim_done = 1U;
        syscfg_set_active_theme(&s_syscfg, "prts");
    }
    if (!g_sim_cfg.fel_first_boot && !g_sim_cfg.ota_upgrade_boot) {
        s_syscfg.migration_flags |= SYSCFG_MIG_V150_CEREMONY;
    }
    s_syscfg_loaded = true;
    return 0;
}

int  vfs_storage_init(bool nand_read_only) { (void)nand_read_only; return 0; }
int  vfs_storage_mount_sd(void) { return 0; }
int  vfs_storage_auto_expand_sd(void) { return 0; }
int  vfs_storage_format_sd_safe(void) { return 0; }
int  vfs_storage_mount_nand(bool mkfs_if_empty) { (void)mkfs_if_empty; return 0; }
int  vfs_storage_format_nand_force(void) { return 0; }
bool vfs_storage_is_sd_mounted(void) { return true; }
bool vfs_storage_is_nand_mounted(void) { return true; }
bool vfs_storage_is_nand_read_only(void) { return false; }
const char *vfs_storage_active_data_drive(void) { return "1:"; }
bool vfs_storage_is_nand_format_blocked(void) { return false; }
bool vfs_nand_should_auto_mkfs(bool dhara_resumed, bool data_blank) { (void)dhara_resumed; (void)data_blank; return false; }
void vfs_storage_invalidate_free_cache(void) {}

void vfs_storage_get_status(vfs_status_t *st)
{
    if (!st) return;
    st->sd_mounted = true;
    st->nand_mounted = true;
    st->nand_read_only = false;
    st->sd_total_kib = 32U * 1024U * 1024U;
    st->sd_free_kib  = 28U * 1024U * 1024U;
    st->nand_total_kib = 80U * 1024U;
    st->nand_free_kib  = 64U * 1024U;
}

void vfs_format_kib(uint32_t kib, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return;
    if (kib >= 1024U * 1024U) {
        snprintf(out, out_sz, "%.1f GB", (double)kib / (1024.0 * 1024.0));
    } else if (kib >= 1024U) {
        snprintf(out, out_sz, "%.1f MB", (double)kib / 1024.0);
    } else {
        snprintf(out, out_sz, "%lu KB", (unsigned long)kib);
    }
}

void vfs_format_kib_pair(uint32_t a_kib, uint32_t b_kib, char *out, size_t out_sz)
{
    char a[32], b[32];
    vfs_format_kib(a_kib, a, sizeof(a));
    vfs_format_kib(b_kib, b, sizeof(b));
    snprintf(out, out_sz, "%s / %s", a, b);
}

bool vfs_resolve_path(const char *logical_path, char *out_fatfs_path, size_t out_sz)
{
    if (!logical_path || !out_fatfs_path || out_sz < 4U) return false;
    const char *p = logical_path;
    if (p[0] == 'A' && p[1] == ':') p += 2;
    if ((p[0] == '0' || p[0] == '1') && p[1] == ':') {
        snprintf(out_fatfs_path, out_sz, "%s", p);
        return true;
    }
    const char *rest = NULL;
    if (has_prefix(p, "/mnt/epass-data/", &rest)) {
        snprintf(out_fatfs_path, out_sz, "1:/%s", rest);
        return true;
    }
    if (strcmp(p, "/mnt/epass-data") == 0) {
        snprintf(out_fatfs_path, out_sz, "1:/");
        return true;
    }
    if (has_prefix(p, "/sd/", &rest)) {
        snprintf(out_fatfs_path, out_sz, "0:/%s", rest);
        return true;
    }
    if (strcmp(p, "/sd") == 0) {
        snprintf(out_fatfs_path, out_sz, "0:/");
        return true;
    }
    return false;
}

syscfg_data_t *vfs_get_syscfg(void)
{
    if (!s_syscfg_loaded) {
        syscfg_defaults(&s_syscfg);
        s_syscfg_loaded = true;
    }
    return &s_syscfg;
}

int vfs_save_syscfg(void)
{
    syscfg_backend_t be = { .read_slot = sim_syscfg_read, .write_slot = sim_syscfg_write, .ctx = NULL };
    return syscfg_save(&be, &s_syscfg);
}

int vfs_storage_sync_nand(void) { return 0; }
nand_dhara_dev_t *vfs_get_nand_dhara(void) { return NULL; }
void epass_safe_reboot(void) { sim_request_quit(); }
