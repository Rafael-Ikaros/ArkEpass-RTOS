/* ArkEPass GalLauncher - virtual asset filesystem over XP3 archives. */
#include "gal_vfs.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char lower_ascii(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (lower_ascii(a[i]) != lower_ascii(b[i])) return false;
    }
    return true;
}

static bool ends_with_ci(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    if (lf > ls) return false;
    return ieq_n(s + (ls - lf), suffix, lf);
}

static bool has_extension(const char *name)
{
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    return strchr(base, '.') != NULL;
}

static void copy_dirname(char *dst, size_t cap, const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash) {
        snprintf(dst, cap, ".");
        return;
    }
    size_t n = (size_t)(slash - path);
    if (n == 0U) n = 1U; /* root */
    if (n >= cap) n = cap - 1U;
    memcpy(dst, path, n);
    dst[n] = '\0';
}

static bool file_exists(const char *full)
{
    FILE *f = fopen(full, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static bool is_directory(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return false;
    closedir(d);
    return true;
}

static int gal_vfs_strcasecmp(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = lower_ascii(*a++), cb = lower_ascii(*b++);
        if (ca != cb) return (unsigned char)ca - (unsigned char)cb;
    }
    return (unsigned char)lower_ascii(*a) - (unsigned char)lower_ascii(*b);
}

typedef struct {
    char name[256];
    int  rank;
} cand_t;

static int archive_rank(const char *name)
{
    if (gal_vfs_strcasecmp(name, "data.xp3") == 0) return 0;
    if (strlen(name) >= 5U && ieq_n(name, "patch", 5U)) return 2;
    return 1;
}

static int cand_cmp(const void *pa, const void *pb)
{
    const cand_t *a = (const cand_t *)pa;
    const cand_t *b = (const cand_t *)pb;
    if (a->rank != b->rank) return a->rank - b->rank;
    return gal_vfs_strcasecmp(a->name, b->name);
}

int gal_vfs_open(gal_vfs_t *vfs, const char *path, char *err, size_t err_cap)
{
    if (!vfs || !path) return -1;
    memset(vfs, 0, sizeof(*vfs));
    /* Accept both separators (Windows host tests pass C:\... paths). */
    char norm[480];
    snprintf(norm, sizeof(norm), "%s", path);
    for (char *p = norm; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    size_t nlen = strlen(norm);
    while (nlen > 1U && norm[nlen - 1U] == '/') norm[--nlen] = '\0';

    /*
     * Loose directory story: story.json marks a game folder.  Images and the
     * .ks script are read straight from FAT, so the user can copy a folder
     * (and edit/replace individual files) without rebuilding an XP3.
     */
    if (is_directory(norm)) {
        char marker[560];
        snprintf(marker, sizeof(marker), "%s/story.json", norm);
        if (file_exists(marker)) {
            vfs->plain = true;
            vfs->count = 0;
            snprintf(vfs->dir, sizeof(vfs->dir), "%s", norm);
            snprintf(vfs->title, sizeof(vfs->title), "%s", norm);
            return 0;
        }
    }

    snprintf(vfs->title, sizeof(vfs->title), "%s", norm);

    copy_dirname(vfs->dir, sizeof(vfs->dir), norm);

    /* Is this directly an archive file? */
    FILE *probe = fopen(norm, "rb");
    bool is_file = (probe != NULL);
    if (probe) fclose(probe);

    /* 96 * 260 bytes = 25 KB: keep this off the LVGL task stack so launching
     * an archive (and later image/script parsing) has ample stack headroom. */
    cand_t *cands = (cand_t *)calloc(96U, sizeof(cand_t));
    if (!cands) {
        if (err && err_cap) snprintf(err, err_cap, "out of memory scanning XP3 files");
        return -1;
    }
    int ncand = 0;
    DIR *d = opendir(vfs->dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL && ncand < 96) {
            if (!ends_with_ci(e->d_name, ".xp3")) continue;
            snprintf(cands[ncand].name, sizeof(cands[ncand].name), "%s", e->d_name);
            cands[ncand].rank = archive_rank(e->d_name);
            ncand++;
        }
        closedir(d);
        qsort(cands, (size_t)ncand, sizeof(cands[0]), cand_cmp);
    }

    if (ncand == 0 && is_file) {
        const char *base = strrchr(norm, '/');
        base = base ? base + 1 : norm;
        snprintf(cands[0].name, sizeof(cands[0].name), "%s", base);
        cands[0].rank = 0;
        ncand = 1;
    }

    for (int i = 0; i < ncand && vfs->count < GAL_VFS_MAX_ARCHIVES; i++) {
        char full[1024];
        if (strcmp(vfs->dir, "/") == 0)
            snprintf(full, sizeof(full), "/%s", cands[i].name);
        else
            snprintf(full, sizeof(full), "%s/%s", vfs->dir, cands[i].name);
        /* Never open the "selected archive" twice: direct-file case with no dir. */
        bool dup = false;
        for (int k = 0; k < vfs->count; k++) {
            if (strcmp(vfs->arcs[k].path, full) == 0) { dup = true; break; }
        }
        if (dup) continue;
        char local_err[128];
        if (xp3_open(&vfs->arcs[vfs->count], full, local_err, sizeof(local_err)) == XP3_OK) {
            vfs->count++;
        }
    }
    if (vfs->count == 0) {
        if (err && err_cap) {
            snprintf(err, err_cap, "no readable XP3 archive in %s", path);
        }
        free(cands);
        return -1;
    }
    free(cands);
    return 0;
}

bool gal_vfs_is_plain(const gal_vfs_t *vfs)
{
    return vfs && vfs->plain;
}

bool gal_vfs_has_exact(gal_vfs_t *vfs, const char *name)
{
    if (!vfs || !name || !name[0]) return false;
    if (vfs->plain) {
        const char *rel = name;
        while (*rel == '/') rel++;
        char full[1024];
        int n = snprintf(full, sizeof(full), "%s/%s", vfs->dir, rel);
        return n > 0 && (size_t)n < sizeof(full) && file_exists(full);
    }
    for (int ai = vfs->count - 1; ai >= 0; ai--) {
        if (xp3_find(&vfs->arcs[ai], name)) return true;
    }
    return false;
}

static bool plain_try(gal_vfs_t *vfs, const char *rel, char *out, size_t cap)
{
    char full[1024];
    int n = snprintf(full, sizeof(full), "%s/%s", vfs->dir, rel);
    if (n <= 0 || (size_t)n >= sizeof(full)) return false;
    FILE *f = fopen(full, "rb");
    if (!f) return false;
    fclose(f);
    if (out && cap) snprintf(out, cap, "%s", rel);
    return true;
}

bool gal_vfs_plain_resolve(gal_vfs_t *vfs, const char *storage,
                           const char *const *exts, size_t ext_count,
                           char *rel_out, size_t rel_cap)
{
    if (!vfs || !vfs->plain || !storage || !storage[0]) return false;
    char base[400];
    snprintf(base, sizeof(base), "%s", storage);
    for (char *p = base; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    char *start = base;
    while (*start == '/') start++;
    size_t bl = strlen(start);
    while (bl > 0U && start[bl - 1U] == '/') start[--bl] = '\0';
    if (!start[0]) return false;

    static const char *const prefixes[] = {
        "", "image/", "bgimage/", "fgimage/", "scenario/", "system/"
    };
    char rel[512];
    bool has_ext = has_extension(start);
    if (has_ext) {
        for (size_t p = 0; p < sizeof(prefixes) / sizeof(prefixes[0]); p++) {
            int n = snprintf(rel, sizeof(rel), "%s%s", prefixes[p], start);
            if (n > 0 && (size_t)n < sizeof(rel) && plain_try(vfs, rel, rel_out, rel_cap))
                return true;
        }
        return false;
    }
    for (size_t p = 0; p < sizeof(prefixes) / sizeof(prefixes[0]); p++) {
        for (size_t e = 0; e < ext_count; e++) {
            int n = snprintf(rel, sizeof(rel), "%s%s%s", prefixes[p], start, exts[e]);
            if (n > 0 && (size_t)n < sizeof(rel) && plain_try(vfs, rel, rel_out, rel_cap))
                return true;
        }
    }
    return false;
}

void gal_vfs_close(gal_vfs_t *vfs)
{
    if (!vfs) return;
    for (int i = 0; i < vfs->count; i++) {
        xp3_close(&vfs->arcs[i]);
    }
    memset(vfs, 0, sizeof(*vfs));
}

static const xp3_entry_t *find_suffix(xp3_archive_t *arc, const char *want)
{
    size_t wl = strlen(want);
    for (size_t i = 0; i < xp3_count(arc); i++) {
        const xp3_entry_t *e = xp3_entry_at(arc, i);
        size_t l = strlen(e->name);
        if (l == wl) {
            if (ieq_n(e->name, want, wl)) return e;
        } else if (l > wl && e->name[l - wl - 1U] == '/' &&
                   ieq_n(e->name + (l - wl), want, wl)) {
            return e;
        }
    }
    return NULL;
}

const xp3_entry_t *gal_vfs_find_asset(gal_vfs_t *vfs, const char *storage,
                                      const char *const *exts, size_t ext_count,
                                      char *chosen, size_t chosen_cap,
                                      xp3_archive_t **owner_out)
{
    if (!vfs || !storage || vfs->count <= 0) return NULL;

    char base[384];
    size_t bl = strlen(storage);
    if (bl >= sizeof(base)) bl = sizeof(base) - 1U;
    for (size_t i = 0; i < bl; i++) base[i] = (storage[i] == '\\') ? '/' : storage[i];
    base[bl] = '\0';
    while (bl > 0U && base[bl - 1U] == '/') base[--bl] = '\0';

    /* Candidate 1: as-is. Later: storage + each extension. */
    for (size_t ci = 0; ci <= (has_extension(base) ? 0U : ext_count); ci++) {
        char want[448];
        if (ci == 0U) {
            snprintf(want, sizeof(want), "%s", base);
        } else {
            snprintf(want, sizeof(want), "%s%s", base, exts[ci - 1U]);
        }
        for (int ai = vfs->count - 1; ai >= 0; ai--) {
            xp3_archive_t *arc = &vfs->arcs[ai];
            const xp3_entry_t *e = xp3_find(arc, want);
            if (!e) e = find_suffix(arc, want);
            if (e) {
                if (chosen && chosen_cap) snprintf(chosen, chosen_cap, "%s", e->name);
                if (owner_out) *owner_out = arc;
                return e;
            }
        }
        if (has_extension(base)) break;
    }
    return NULL;
}

uint8_t *gal_vfs_read_asset(gal_vfs_t *vfs, const char *storage,
                            const char *const *exts, size_t ext_count,
                            size_t *out_len, size_t max_bytes,
                            char *chosen, size_t chosen_cap)
{
    if (out_len) *out_len = 0U;
    if (vfs && vfs->plain) {
        char rel[512];
        if (!gal_vfs_plain_resolve(vfs, storage, exts, ext_count, rel, sizeof(rel)))
            return NULL;
        char full[1024];
        int fn = snprintf(full, sizeof(full), "%s/%s", vfs->dir, rel);
        if (fn <= 0 || (size_t)fn >= sizeof(full)) return NULL;
        FILE *fp = fopen(full, "rb");
        if (!fp) return NULL;
        if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
        long sz = ftell(fp);
        if (sz < 0 || (uint64_t)sz > (uint64_t)max_bytes || fseek(fp, 0, SEEK_SET) != 0) {
            fclose(fp);
            return NULL;
        }
        size_t len = (size_t)sz;
        uint8_t *buf = (uint8_t *)malloc(len ? len : 1U);
        if (!buf) { fclose(fp); return NULL; }
        if (len && fread(buf, 1U, len, fp) != len) {
            free(buf);
            fclose(fp);
            return NULL;
        }
        fclose(fp);
        if (out_len) *out_len = len;
        if (chosen && chosen_cap) snprintf(chosen, chosen_cap, "%s", rel);
        return buf;
    }
    xp3_archive_t *owner = NULL;
    const xp3_entry_t *e = gal_vfs_find_asset(vfs, storage, exts, ext_count,
                                              chosen, chosen_cap, &owner);
    if (!e || !owner) return NULL;
    if (xp3_entry_is_encrypted(e)) return NULL;
    uint8_t *buf = NULL;
    int64_t n = xp3_entry_read_alloc(owner, e, &buf, max_bytes);
    if (n < 0) {
        free(buf);
        return NULL;
    }
    if (out_len) *out_len = (size_t)n;
    return buf;
}
