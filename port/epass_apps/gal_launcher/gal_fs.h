/* Small FatFs-backed write helpers for the Gal launcher.
 *
 * Kept in a separate translation unit because FatFs' DIR typedef collides
 * with the firmware POSIX <dirent.h> wrapper used by the browser. */
#ifndef EPASS_GAL_FS_H
#define EPASS_GAL_FS_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void gal_fs_mkdir(const char *posix_path);
void gal_fs_unlink(const char *posix_path);
bool gal_fs_write(const char *posix_path, const void *data, size_t len);
bool gal_fs_read_at(const char *posix_path, size_t offset,
                    void *data, size_t len, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* EPASS_GAL_FS_H */
