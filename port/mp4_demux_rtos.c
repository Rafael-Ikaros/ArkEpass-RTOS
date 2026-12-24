#include "vdec/mp4_demux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EPASS_HOST_TEST
#include "ff.h"
#include "romfs_assets.h"
#include "vfs_storage.h"
#endif

#define FOURCC(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define MP4_MAX_MOOV_SIZE   (4U * 1024U * 1024U)
#define MP4_MAX_SAMPLE_SIZE (4U * 1024U * 1024U)
#define MP4_MAX_EXTRADATA   (64U * 1024U)
#define MP4_MAX_STREAMS     8

typedef struct {
    bool in_use;
#ifdef EPASS_HOST_TEST
    FILE *fp;
#else
    bool is_rom;
    const romfs_entry_t *rom;
    FIL fil;
#endif
    uint64_t file_size;
} mp4_stream_slot_t;

static mp4_stream_slot_t s_slots[MP4_MAX_STREAMS];

static uint32_t rd_u16(const uint8_t *p)
{
    return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t rd_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t rd_u64(const uint8_t *p)
{
    return ((uint64_t)rd_u32(p) << 32) | rd_u32(p + 4);
}

struct box_iter {
    const uint8_t *p;
    const uint8_t *end;
};

static void box_iter_init(struct box_iter *it, const uint8_t *data, uint64_t size)
{
    it->p = data;
    it->end = data + size;
}

static bool box_next(struct box_iter *it, uint32_t *type,
                     const uint8_t **payload, uint64_t *payload_size)
{
    const uint8_t *p = it->p;
    uint64_t size;
    unsigned int hdr = 8;
    uint64_t avail = (uint64_t)(it->end - p);

    if (avail < 8) {
        return false;
    }

    size = rd_u32(p);
    *type = rd_u32(p + 4);

    if (size == 1) {
        if (avail < 16) {
            return false;
        }
        size = rd_u64(p + 8);
        hdr = 16;
    } else if (size == 0) {
        size = avail;
    }

    if (size < hdr || size > avail) {
        return false;
    }

    *payload = p + hdr;
    *payload_size = size - hdr;
    it->p = p + size;
    return true;
}

static bool find_box(const uint8_t *data, uint64_t size, uint32_t type,
                     const uint8_t **payload, uint64_t *payload_size)
{
    struct box_iter it;
    uint32_t t;

    box_iter_init(&it, data, size);
    while (box_next(&it, &t, payload, payload_size)) {
        if (t == type) {
            return true;
        }
    }
    return false;
}

static int parse_stsd(struct mp4_demux *m, const uint8_t *data, uint64_t size)
{
    const uint8_t *entry, *cfg;
    uint64_t cfg_size;
    uint32_t fmt, entry_count;

    if (size < 8) {
        return -1;
    }
    entry_count = rd_u32(data + 4);
    if (entry_count == 0) {
        return -1;
    }

    entry = data + 8;
    if (entry + 8 > data + size) {
        return -1;
    }

    fmt = rd_u32(entry + 4);
    switch (fmt) {
    case FOURCC('a', 'v', 'c', '1'):
    case FOURCC('a', 'v', 'c', '3'):
        m->codec = MP4_CODEC_H264;
        break;
    case FOURCC('h', 'v', 'c', '1'):
    case FOURCC('h', 'e', 'v', '1'):
        m->codec = MP4_CODEC_H265;
        break;
    default:
        fprintf(stderr, "mp4: unsupported format '%.4s'\n", (const char *)(entry + 4));
        return -1;
    }

    if (entry + 8 + 28 <= data + size) {
        m->width = rd_u16(entry + 8 + 24);
        m->height = rd_u16(entry + 8 + 26);
    }

    {
        uint64_t entry_size = rd_u32(entry);
        const uint8_t *children = entry + 8 + 78;
        uint64_t children_size;

        if (entry_size < 8 + 78 || entry + entry_size > data + size) {
            return -1;
        }
        children_size = entry_size - (8 + 78);

        uint32_t cfg_type = (m->codec == MP4_CODEC_H264)
            ? FOURCC('a', 'v', 'c', 'C') : FOURCC('h', 'v', 'c', 'C');
        if (!find_box(children, children_size, cfg_type, &cfg, &cfg_size)) {
            fprintf(stderr, "mp4: missing decoder config box\n");
            return -1;
        }
    }

    m->extradata = (uint8_t *)cfg;
    m->extradata_size = (unsigned int)cfg_size;

    if (m->codec == MP4_CODEC_H264) {
        if (cfg_size < 5) {
            return -1;
        }
        m->nal_length_size = (cfg[4] & 0x3U) + 1U;
    } else {
        if (cfg_size < 23) {
            return -1;
        }
        m->nal_length_size = (cfg[21] & 0x3U) + 1U;
    }
    return 0;
}

static int build_samples(struct mp4_demux *m, const uint8_t *stbl, uint64_t stbl_size)
{
    const uint8_t *stsz, *stsc, *stco, *co64, *stts, *stss;
    uint64_t stsz_sz, stsc_sz, stco_sz, co64_sz, stts_sz, stss_sz;
    uint32_t sample_count, sample_size_default, chunk_count;
    bool is_co64 = false;

    if (!find_box(stbl, stbl_size, FOURCC('s', 't', 's', 'z'), &stsz, &stsz_sz) ||
        !find_box(stbl, stbl_size, FOURCC('s', 't', 's', 'c'), &stsc, &stsc_sz)) {
        return -1;
    }
    if (find_box(stbl, stbl_size, FOURCC('s', 't', 'c', 'o'), &stco, &stco_sz)) {
        is_co64 = false;
    } else if (find_box(stbl, stbl_size, FOURCC('c', 'o', '6', '4'), &co64, &co64_sz)) {
        is_co64 = true;
        stco = co64;
        stco_sz = co64_sz;
    } else {
        return -1;
    }

    if (stsz_sz < 12) {
        return -1;
    }
    sample_size_default = rd_u32(stsz + 4);
    sample_count = rd_u32(stsz + 8);
    if (sample_count == 0) {
        return -1;
    }
    if (sample_size_default == 0) {
        if ((uint64_t)sample_count > (stsz_sz - 12) / 4) {
            return -1;
        }
    } else if ((uint64_t)sample_count * sample_size_default > m->map_size) {
        return -1;
    }

    chunk_count = (stco_sz >= 8) ? rd_u32(stco + 4) : 0;
    if (chunk_count == 0 || chunk_count > (stco_sz - 8) / (is_co64 ? 8 : 4)) {
        return -1;
    }

    m->samples = calloc(sample_count, sizeof(*m->samples));
    if (!m->samples) {
        return -1;
    }
    m->samples_count = sample_count;

    for (unsigned int s = 0; s < sample_count; s++) {
        if (sample_size_default != 0) {
            m->samples[s].size = sample_size_default;
        } else {
            const uint8_t *e = stsz + 12 + (uint64_t)s * 4;
            if (e + 4 > stsz + stsz_sz) {
                goto fail;
            }
            m->samples[s].size = rd_u32(e);
        }
        m->samples[s].sync = true;
        if (m->samples[s].size > m->max_sample_size) {
            m->max_sample_size = m->samples[s].size;
        }
    }

    {
        uint32_t stsc_entries = (stsc_sz >= 8) ? rd_u32(stsc + 4) : 0;
        const uint8_t *e = stsc + 8;
        uint32_t sample_idx = 0;

        if (stsc_entries == 0) {
            goto fail;
        }
        for (uint32_t ci = 0; ci < chunk_count && sample_idx < sample_count; ci++) {
            uint32_t chunk_no = ci + 1;
            uint32_t spc = 0;
            uint64_t off;

            for (uint32_t k = 0; k < stsc_entries; k++) {
                const uint8_t *ek = e + (uint64_t)k * 12;
                if (ek + 12 > stsc + stsc_sz) {
                    goto fail;
                }
                if (rd_u32(ek) <= chunk_no) {
                    spc = rd_u32(ek + 4);
                } else {
                    break;
                }
            }
            if (spc == 0) {
                continue;
            }
            off = is_co64 ? rd_u64(stco + 8 + (uint64_t)ci * 8)
                          : rd_u32(stco + 8 + (uint64_t)ci * 4);
            for (uint32_t k = 0; k < spc && sample_idx < sample_count; k++) {
                m->samples[sample_idx].offset = off;
                off += m->samples[sample_idx].size;
                sample_idx++;
            }
        }
        if (sample_idx < sample_count) {
            m->samples_count = sample_idx;
        }
    }

    if (find_box(stbl, stbl_size, FOURCC('s', 't', 's', 's'), &stss, &stss_sz)) {
        uint32_t n = (stss_sz >= 8) ? rd_u32(stss + 4) : 0;
        for (unsigned int s = 0; s < m->samples_count; s++) {
            m->samples[s].sync = false;
        }
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t *e = stss + 8 + (uint64_t)i * 4;
            if (e + 4 > stss + stss_sz) {
                break;
            }
            uint32_t idx = rd_u32(e);
            if (idx >= 1 && idx <= m->samples_count) {
                m->samples[idx - 1].sync = true;
            }
        }
    }

    if (find_box(stbl, stbl_size, FOURCC('s', 't', 't', 's'), &stts, &stts_sz) &&
        stts_sz >= 16 && rd_u32(stts + 4) >= 1) {
        m->stts_delta = rd_u32(stts + 12);
    }
    return 0;

fail:
    free(m->samples);
    m->samples = NULL;
    m->samples_count = 0;
    return -1;
}

static bool parse_trak(struct mp4_demux *m, const uint8_t *trak, uint64_t size)
{
    const uint8_t *mdia, *hdlr, *minf, *stbl, *stsd, *tkhd;
    uint64_t mdia_sz, hdlr_sz, minf_sz, stbl_sz, stsd_sz, tkhd_sz;

    if (!find_box(trak, size, FOURCC('m', 'd', 'i', 'a'), &mdia, &mdia_sz) ||
        !find_box(mdia, mdia_sz, FOURCC('h', 'd', 'l', 'r'), &hdlr, &hdlr_sz) ||
        hdlr_sz < 12 || rd_u32(hdlr + 8) != FOURCC('v', 'i', 'd', 'e') ||
        !find_box(mdia, mdia_sz, FOURCC('m', 'i', 'n', 'f'), &minf, &minf_sz) ||
        !find_box(minf, minf_sz, FOURCC('s', 't', 'b', 'l'), &stbl, &stbl_sz) ||
        !find_box(stbl, stbl_sz, FOURCC('s', 't', 's', 'd'), &stsd, &stsd_sz)) {
        return false;
    }

    if (parse_stsd(m, stsd, stsd_sz) < 0) {
        return false;
    }

    if (find_box(trak, size, FOURCC('t', 'k', 'h', 'd'), &tkhd, &tkhd_sz) && tkhd_sz >= 8) {
        unsigned int w = rd_u32(tkhd + tkhd_sz - 8) >> 16;
        unsigned int h = rd_u32(tkhd + tkhd_sz - 4) >> 16;
        if (w && h) {
            m->width = w;
            m->height = h;
        }
    }

    if (build_samples(m, stbl, stbl_sz) < 0) {
        return false;
    }

    {
        const uint8_t *mdhd;
        uint64_t mdhd_sz;
        uint32_t timescale = 0;

        if (find_box(mdia, mdia_sz, FOURCC('m', 'd', 'h', 'd'), &mdhd, &mdhd_sz) &&
            mdhd_sz >= 16 && (!mdhd[0] || mdhd_sz >= 24)) {
            timescale = rd_u32(mdhd + (mdhd[0] == 1 ? 20 : 12));
        }
        if (timescale && m->stts_delta) {
            uint64_t us = (uint64_t)m->stts_delta * 1000000ULL;
            if (us / timescale > UINT32_MAX) {
                return false;
            }
            m->frame_duration_us = (uint32_t)(us / timescale);
            m->fraction = (uint32_t)(us % timescale);
            m->denominator = timescale;
        }
    }
    return true;
}

static int alloc_slot(void)
{
    for (int i = 0; i < MP4_MAX_STREAMS; i++) {
        if (!s_slots[i].in_use) {
            memset(&s_slots[i], 0, sizeof(s_slots[i]));
            s_slots[i].in_use = true;
            return i;
        }
    }
    return -1;
}

static int stream_pread(mp4_stream_slot_t *st, void *buf, uint32_t len, uint64_t offset)
{
    if (offset + len > st->file_size) {
        return -1;
    }
#ifdef EPASS_HOST_TEST
    if (fseek(st->fp, (long)offset, SEEK_SET) != 0) {
        return -1;
    }
    return (fread(buf, 1, len, st->fp) == len) ? 0 : -1;
#else
    if (st->is_rom) {
        memcpy(buf, st->rom->data + offset, len);
        return 0;
    }
    if ((uint64_t)f_tell(&st->fil) != offset) {
        if (f_lseek(&st->fil, (FSIZE_t)offset) != FR_OK) {
            return -1;
        }
    }
    UINT br = 0;
    if (f_read(&st->fil, buf, len, &br) != FR_OK || br != len) {
        return -1;
    }
    return 0;
#endif
}

static int load_moov_box(mp4_stream_slot_t *st, uint8_t **moov_buf, uint64_t *moov_sz)
{
    uint64_t pos = 0;
    while (pos + 8 <= st->file_size) {
        uint8_t hdr[16];
        if (stream_pread(st, hdr, 8, pos) != 0) {
            return -1;
        }
        uint64_t sz = rd_u32(hdr);
        uint32_t tp = rd_u32(hdr + 4);
        uint64_t hsz = 8;
        if (sz == 1) {
            if (pos + 16 > st->file_size || stream_pread(st, hdr + 8, 8, pos + 8) != 0) {
                return -1;
            }
            sz = rd_u64(hdr + 8);
            hsz = 16;
        } else if (sz == 0) {
            sz = st->file_size - pos;
        }
        if (sz < hsz || pos + sz > st->file_size) {
            return -1;
        }
        if (tp == FOURCC('m', 'o', 'o', 'v')) {
            uint64_t psz = sz - hsz;
            if (psz == 0 || psz > MP4_MAX_MOOV_SIZE) {
                return -1;
            }
            uint8_t *buf = malloc((size_t)psz);
            if (!buf) {
                return -1;
            }
            if (stream_pread(st, buf, (uint32_t)psz, pos + hsz) != 0) {
                free(buf);
                return -1;
            }
            *moov_buf = buf;
            *moov_sz = psz;
            return 0;
        }
        pos += sz;
    }
    return -1;
}

int mp4_open(struct mp4_demux *m, const char *path)
{
    uint8_t *moov_buf = NULL;
    uint64_t moov_sz = 0;
    int slot;

    if (!m || !path) {
        return -1;
    }
    memset(m, 0, sizeof(*m));
    m->fd = -1;

    slot = alloc_slot();
    if (slot < 0) {
        return -1;
    }
    mp4_stream_slot_t *st = &s_slots[slot];

#ifdef EPASS_HOST_TEST
    st->fp = fopen(path, "rb");
    if (!st->fp) {
        s_slots[slot].in_use = false;
        return -1;
    }
    fseek(st->fp, 0, SEEK_END);
    st->file_size = (uint64_t)ftell(st->fp);
    fseek(st->fp, 0, SEEK_SET);
#else
    char fpath[256];
    if (vfs_resolve_path(path, fpath, sizeof(fpath)) &&
        f_open(&st->fil, fpath, FA_READ) == FR_OK) {
        st->is_rom = false;
        st->file_size = (uint64_t)f_size(&st->fil);
    } else {
        const romfs_entry_t *rom = romfs_assets_find(path);
        if (!rom) {
            s_slots[slot].in_use = false;
            fprintf(stderr, "mp4: cannot open %s\n", path);
            return -1;
        }
        st->is_rom = true;
        st->rom = rom;
        st->file_size = rom->size;
    }
#endif
    m->fd = slot;
    m->map_size = st->file_size;

    const uint8_t *moov = NULL;
#ifndef EPASS_HOST_TEST
    if (st->is_rom) {
        if (!find_box(st->rom->data, st->rom->size, FOURCC('m', 'o', 'o', 'v'), &moov, &moov_sz)) {
            fprintf(stderr, "mp4: no moov in romfs %s\n", path);
            goto fail;
        }
    } else
#endif
    {
        if (load_moov_box(st, &moov_buf, &moov_sz) != 0) {
            fprintf(stderr, "mp4: no moov in %s\n", path);
            goto fail;
        }
        moov = moov_buf;
    }

    struct box_iter it;
    uint32_t type;
    const uint8_t *payload;
    uint64_t payload_sz;
    bool found = false;

    box_iter_init(&it, moov, moov_sz);
    while (box_next(&it, &type, &payload, &payload_sz)) {
        if (type != FOURCC('t', 'r', 'a', 'k')) {
            continue;
        }
        if (parse_trak(m, payload, payload_sz)) {
            found = true;
            break;
        }
    }
    if (!found) {
        fprintf(stderr, "mp4: no usable video track in %s\n", path);
        goto fail;
    }

    if (m->max_sample_size > MP4_MAX_SAMPLE_SIZE ||
        m->extradata_size > MP4_MAX_EXTRADATA) {
        fprintf(stderr, "mp4: implausible sizes\n");
        goto fail;
    }

    if (m->extradata_size) {
        uint8_t *ed = malloc(m->extradata_size);
        if (!ed) {
            goto fail;
        }
        memcpy(ed, m->extradata, m->extradata_size);
        m->extradata = ed;
    } else {
        m->extradata = NULL;
    }

#ifndef EPASS_HOST_TEST
    if (st->is_rom) {
        m->sample_buf = NULL;
        m->sample_buf_cap = 0;
    } else
#endif
    {
        bool is_hd = ((uint32_t)m->width * (uint32_t)m->height) > (512U * 512U);
        uint32_t target_win = is_hd ? (256U * 1024U) : (64U * 1024U);
        uint32_t cap = m->max_sample_size;
        if (cap < target_win && m->samples_count > 1U) {
            uint64_t want = (m->map_size < (uint64_t)target_win) ? m->map_size : (uint64_t)target_win;
            if ((uint32_t)want > cap) {
                cap = (uint32_t)want;
            }
        }
        m->sample_buf_cap = cap;
        m->window.start = 0ULL;
        m->window.bytes = 0U;
        m->sample_buf = malloc(m->sample_buf_cap ? m->sample_buf_cap : 1U);
        if (!m->sample_buf) {
            free(m->extradata);
            m->extradata = NULL;
            goto fail;
        }
    }

    free(moov_buf);
    return 0;

fail:
    free(moov_buf);
    m->extradata = NULL; /* was pointing inside moov_buf or rom */
    mp4_close(m);
    return -1;
}

void mp4_close(struct mp4_demux *m)
{
    if (!m) {
        return;
    }
    if (m->samples) {
        free(m->samples);
    }
    if (m->extradata) {
        free(m->extradata);
    }
    if (m->sample_buf) {
        free(m->sample_buf);
    }
    if (m->fd >= 0 && m->fd < MP4_MAX_STREAMS && s_slots[m->fd].in_use) {
        mp4_stream_slot_t *st = &s_slots[m->fd];
#ifdef EPASS_HOST_TEST
        if (st->fp) {
            fclose(st->fp);
        }
#else
        if (!st->is_rom) {
            f_close(&st->fil);
        }
#endif
        memset(st, 0, sizeof(*st));
    }
    memset(m, 0, sizeof(*m));
    m->fd = -1;
}

int mp4_read_sample(struct mp4_demux *m, unsigned int index,
                    const uint8_t **data, uint32_t *size)
{
    if (!m || index >= m->samples_count || m->fd < 0 || m->fd >= MP4_MAX_STREAMS) {
        return MP4_ERR_RANGE;
    }
    mp4_stream_slot_t *st = &s_slots[m->fd];
    if (!st->in_use) {
        return MP4_ERR_IO;
    }
    const struct mp4_sample *s = &m->samples[index];

#ifndef EPASS_HOST_TEST
    if (st->is_rom) {
        if (s->offset + s->size > st->file_size) {
            return MP4_ERR_IO;
        }
        if (data) *data = st->rom->data + s->offset;
        if (size) *size = s->size;
        return MP4_OK;
    }
#endif

    if (s->size > m->sample_buf_cap) {
        return MP4_ERR_RANGE;
    }
    /* Coalesce adjacent video samples (<= 256 KiB for HD, <= 64 KiB for SD) to slash FatFS/SD reads. */
    uint32_t rel = f1_window_hit(&m->window, s->offset, s->size);
    if (rel == UINT32_MAX) {
        bool is_hd = ((uint32_t)m->width * (uint32_t)m->height) > (512U * 512U);
        uint32_t max_win = is_hd ? (256U * 1024U) : (64U * 1024U);
        unsigned int max_coalesce = is_hd ? 16U : 8U;
        uint32_t bytes = s->size;
        for (unsigned int k = 1U; k < max_coalesce && k < m->samples_count - index; k++) {
            const struct mp4_sample *next = s + k;
            if (!next->size || next->offset < s->offset ||
                next->offset - s->offset != (uint64_t)bytes ||
                next->size > m->sample_buf_cap - bytes ||
                bytes >= max_win || next->size > max_win - bytes) {
                break;
            }
            bytes += next->size;
        }
        m->window.bytes = 0U;
        if (stream_pread(st, m->sample_buf, bytes, s->offset) != 0) {
            return MP4_ERR_IO;
        }
        m->window.start = s->offset;
        m->window.bytes = bytes;
        rel = 0U;
    }
    if (data) *data = m->sample_buf + rel;
    if (size) *size = s->size;
    return MP4_OK;
}
