/*
 * ArkEPass GalLauncher - XP3 archive reader
 *
 * Reads standard KiriKiri XP3 archives (v1 index and the KiriKiriZ v2 index
 * wrapper), including zlib-compressed index, zlib-compressed file segments,
 * UTF-16LE entry names and multiple segments per file.
 *
 * Unsupported (reported as encrypted/unsupported): per-game content filters
 * that XOR/encrypt file data, protected names and custom chunk types.
 */
#ifndef EPASS_GAL_XP3_H
#define EPASS_GAL_XP3_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XP3_MAGIC_LEN 11
#define XP3_MAX_INDEX_BYTES (32U * 1024U * 1024U)

typedef struct {
    uint64_t offset;     /* absolute offset of this segment in the archive */
    uint64_t orig_size;  /* decompressed size */
    uint64_t comp_size;  /* stored size */
    uint32_t flags;      /* raw segm flags */
    bool     compressed; /* (flags & 7) == 1 */
} xp3_segment_t;

typedef struct {
    char          *name;       /* UTF-8, '/' separators */
    uint32_t       info_flags; /* raw info chunk flags */
    uint32_t       adler32;
    xp3_segment_t *segments;
    size_t         segment_count;
    uint64_t       orig_size;  /* sum of segment original sizes */
    uint64_t       comp_size;  /* sum of segment stored sizes */
} xp3_entry_t;

typedef struct {
    char         path[512];
    FILE        *fp;
    uint64_t     file_size;
    xp3_entry_t *entries;
    size_t       entry_count;
} xp3_archive_t;

/* Error codes returned by xp3_open(). */
enum {
    XP3_OK            = 0,
    XP3_ERR_ARG       = -1,
    XP3_ERR_IO        = -2,
    XP3_ERR_MAGIC     = -3,
    XP3_ERR_CORRUPT   = -4,
    XP3_ERR_ENCRYPTED = -5,
    XP3_ERR_NOMEM     = -6
};

int xp3_open(xp3_archive_t *arc, const char *path, char *err, size_t err_cap);
void xp3_close(xp3_archive_t *arc);

size_t xp3_count(const xp3_archive_t *arc);
const xp3_entry_t *xp3_entry_at(const xp3_archive_t *arc, size_t index);
/* Case-insensitive, backslash-normalised lookup. Returns NULL if absent. */
const xp3_entry_t *xp3_find(const xp3_archive_t *arc, const char *name);

bool xp3_entry_is_encrypted(const xp3_entry_t *e);

/*
 * Read a whole entry.
 * xp3_entry_read_alloc() allocates a buffer of exactly e->orig_size bytes
 * (caller frees). Returns byte count >= 0 on success, negative on error.
 */
int64_t xp3_entry_read_alloc(xp3_archive_t *arc, const xp3_entry_t *e,
                             uint8_t **out, size_t max_bytes);
int64_t xp3_entry_read(xp3_archive_t *arc, const xp3_entry_t *e,
                       void *dst, size_t max_bytes);

#ifdef __cplusplus
}
#endif

#endif /* EPASS_GAL_XP3_H */
