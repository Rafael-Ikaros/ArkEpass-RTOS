/* ArkEPass GalLauncher - virtual asset filesystem over one or more XP3s. */
#ifndef EPASS_GAL_VFS_H
#define EPASS_GAL_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xp3.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAL_VFS_MAX_ARCHIVES 8

typedef struct {
    xp3_archive_t arcs[GAL_VFS_MAX_ARCHIVES];
    int           count;      /* number of opened archives, low -> high priority */
    bool          plain;      /* directory story (story.json + loose assets) */
    char          dir[480];   /* directory containing the archives */
    char          title[480]; /* chosen archive path or directory */
} gal_vfs_t;

/* Open an .xp3 file or a directory. All *.xp3 in the same directory are
 * attached with data.xp3 lowest priority and patch*.xp3 highest. */
int gal_vfs_open(gal_vfs_t *vfs, const char *path, char *err, size_t err_cap);
void gal_vfs_close(gal_vfs_t *vfs);

/* Case-insensitive lookup. If storage omits the extension, each extension in
 * exts[] is tried. Also tries directory-less suffix matching, so
 * storage="bg01" finds "image/bg01.png". Returns the winning entry and writes
 * its full name into chosen (if non-NULL). */
const xp3_entry_t *gal_vfs_find_asset(gal_vfs_t *vfs, const char *storage,
                                      const char *const *exts, size_t ext_count,
                                      char *chosen, size_t chosen_cap,
                                      xp3_archive_t **owner_out);

/* Resolve + read a whole asset. Returns malloc'd bytes or NULL. */
uint8_t *gal_vfs_read_asset(gal_vfs_t *vfs, const char *storage,
                            const char *const *exts, size_t ext_count,
                            size_t *out_len, size_t max_bytes,
                            char *chosen, size_t chosen_cap);

bool gal_vfs_is_plain(const gal_vfs_t *vfs);

/* Exact (non-suffix) lookup, used for choosing the scenario entry. */
bool gal_vfs_has_exact(gal_vfs_t *vfs, const char *name);

/* Directory-story lookup: resolve storage + extensions to a relative path
 * such as "image/bg01.jpg". Returns false for XP3-backed VFS. */
bool gal_vfs_plain_resolve(gal_vfs_t *vfs, const char *storage,
                           const char *const *exts, size_t ext_count,
                           char *rel_out, size_t rel_cap);

static const char *const GAL_IMAGE_EXTS[] = {
    ".png", ".jpg", ".jpeg", ".bmp", ".webp", ".gif", ".tlg"
};
#define GAL_IMAGE_EXT_COUNT (sizeof(GAL_IMAGE_EXTS) / sizeof(GAL_IMAGE_EXTS[0]))
static const char *const GAL_SCRIPT_EXTS[] = { ".ks" };
#define GAL_SCRIPT_EXT_COUNT (sizeof(GAL_SCRIPT_EXTS) / sizeof(GAL_SCRIPT_EXTS[0]))
static const char *const GAL_AUDIO_EXTS[] = {
    ".ogg", ".wav", ".mp3", ".opus", ".flac", ".m4a"
};
#define GAL_AUDIO_EXT_COUNT (sizeof(GAL_AUDIO_EXTS) / sizeof(GAL_AUDIO_EXTS[0]))

#ifdef __cplusplus
}
#endif

#endif /* EPASS_GAL_VFS_H */
