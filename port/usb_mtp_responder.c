#include "usb_mtp_responder.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EPASS_HOST_TEST
#include "ff.h"
#include "vfs_storage.h"
extern void epass_storage_will_modify_path(const char *fatfs_path);
#endif

/* MTP / PTP container types */
#define MTP_CONT_COMMAND   0x0001U
#define MTP_CONT_DATA      0x0002U
#define MTP_CONT_RESPONSE  0x0003U
#define MTP_CONT_EVENT     0x0004U

/* MTP / PTP opcodes */
#define MTP_OP_GET_DEVICE_INFO        0x1001U
#define MTP_OP_OPEN_SESSION           0x1002U
#define MTP_OP_CLOSE_SESSION          0x1003U
#define MTP_OP_GET_STORAGE_IDS        0x1004U
#define MTP_OP_GET_STORAGE_INFO       0x1005U
#define MTP_OP_GET_NUM_OBJECTS        0x1006U
#define MTP_OP_GET_OBJECT_HANDLES     0x1007U
#define MTP_OP_GET_OBJECT_INFO        0x1008U
#define MTP_OP_GET_OBJECT             0x1009U
#define MTP_OP_DELETE_OBJECT          0x100BU
#define MTP_OP_SEND_OBJECT_INFO       0x100CU
#define MTP_OP_SEND_OBJECT            0x100DU
#define MTP_OP_GET_DEV_PROP_DESC      0x1014U
#define MTP_OP_GET_DEV_PROP_VALUE     0x1015U
#define MTP_OP_SET_DEV_PROP_VALUE     0x1016U
#define MTP_OP_GET_PARTIAL_OBJECT     0x101BU
#define MTP_OP_GET_OBJ_PROPS_SUPP     0x9801U
#define MTP_OP_GET_OBJ_PROP_DESC      0x9802U
#define MTP_OP_GET_OBJ_PROP_VALUE     0x9803U
#define MTP_OP_SET_OBJ_PROP_VALUE     0x9804U
#define MTP_OP_GET_OBJ_PROP_LIST      0x9805U
#define MTP_OP_GET_OBJ_REFERENCES     0x9810U

/* MTP / PTP response codes */
#define MTP_RESP_OK                   0x2001U
#define MTP_RESP_GENERAL_ERROR        0x2002U
#define MTP_RESP_SESSION_NOT_OPEN     0x2003U
#define MTP_RESP_OP_NOT_SUPPORTED     0x2005U
#define MTP_RESP_PARAM_NOT_SUPPORTED  0x2006U
#define MTP_RESP_INVALID_STORAGE_ID   0x2008U
#define MTP_RESP_INVALID_OBJ_HANDLE   0x2009U
#define MTP_RESP_DEV_PROP_NOT_SUPP    0x200AU
#define MTP_RESP_STORE_READ_ONLY      0x200EU
#define MTP_RESP_NO_VALID_OBJ_INFO    0x2015U
#define MTP_RESP_SESSION_ALREADY_OPEN 0x201EU
#define MTP_RESP_OBJ_PROP_NOT_SUPP    0xA80AU

/* Object formats */
#define MTP_FMT_UNDEFINED             0x3000U
#define MTP_FMT_ASSOCIATION           0x3001U
#define MTP_FMT_TEXT                  0x3004U
#define MTP_FMT_JPEG                  0x3801U
#define MTP_FMT_PNG                   0x380BU
#define MTP_FMT_MP4                   0xB982U

/* Properties */
#define MTP_DPROP_FRIENDLY_NAME       0xD402U
#define MTP_OPROP_STORAGE_ID          0xDC01U
#define MTP_OPROP_OBJ_FORMAT          0xDC02U
#define MTP_OPROP_PROT_STATUS         0xDC03U
#define MTP_OPROP_OBJ_SIZE            0xDC04U
#define MTP_OPROP_OBJ_FILENAME        0xDC07U
#define MTP_OPROP_PARENT_OBJ          0xDC0BU
#define MTP_OPROP_PERSISTENT_UID      0xDC41U
#define MTP_OPROP_NAME                0xDC44U

/* Little-endian helpers */
static inline uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static inline void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)(v >> 24);
}

static inline void wr64(uint8_t *p, uint64_t v)
{
    wr32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    wr32(p + 4, (uint32_t)(v >> 32));
}

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   pos;
} pack_t;

static void pk_u8(pack_t *pk, uint8_t v)
{
    if (pk->pos + 1U <= pk->cap) pk->buf[pk->pos++] = v;
}

static void pk_u16(pack_t *pk, uint16_t v)
{
    if (pk->pos + 2U <= pk->cap) { wr16(pk->buf + pk->pos, v); pk->pos += 2U; }
}

static void pk_u32(pack_t *pk, uint32_t v)
{
    if (pk->pos + 4U <= pk->cap) { wr32(pk->buf + pk->pos, v); pk->pos += 4U; }
}

static void pk_u64(pack_t *pk, uint64_t v)
{
    if (pk->pos + 8U <= pk->cap) { wr64(pk->buf + pk->pos, v); pk->pos += 8U; }
}

/* Encode UTF-8 string as MTP UTF-16LE string (1-byte char count incl. NUL + uint16[]) */
static void pk_str(pack_t *pk, const char *s)
{
    if (!s || !s[0]) {
        pk_u8(pk, 0);
        return;
    }
    uint16_t u16[128];
    size_t n = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p && n < 126U) {
        uint32_t cp;
        if ((*p & 0x80U) == 0U) {
            cp = *p++;
        } else if ((*p & 0xE0U) == 0xC0U && p[1]) {
            cp = ((uint32_t)(p[0] & 0x1FU) << 6) | (uint32_t)(p[1] & 0x3FU);
            p += 2;
        } else if ((*p & 0xF0U) == 0xE0U && p[1] && p[2]) {
            cp = ((uint32_t)(p[0] & 0x0FU) << 12) |
                 ((uint32_t)(p[1] & 0x3FU) << 6) |
                 (uint32_t)(p[2] & 0x3FU);
            p += 3;
        } else {
            cp = '?';
            p++;
        }
        u16[n++] = (uint16_t)(cp & 0xFFFFU);
    }
    u16[n++] = 0;
    pk_u8(pk, (uint8_t)n);
    for (size_t i = 0; i < n; i++) {
        pk_u16(pk, u16[i]);
    }
}

/* Decode MTP UTF-16LE string into UTF-8 */
static size_t dec_str(const uint8_t *p, size_t avail, char *out, size_t out_sz)
{
    if (!out || out_sz == 0U) return 0;
    out[0] = '\0';
    if (avail < 1U) return 0;
    uint8_t nchars = p[0];
    size_t consumed = 1U + (size_t)nchars * 2U;
    if (consumed > avail) return avail;
    size_t pos = 0;
    for (uint8_t i = 0; i < nchars; i++) {
        uint16_t ch = rd16(p + 1U + (size_t)i * 2U);
        if (ch == 0U) break;
        if (ch < 0x80U) {
            if (pos + 1U < out_sz) out[pos++] = (char)ch;
        } else if (ch < 0x800U) {
            if (pos + 2U < out_sz) {
                out[pos++] = (char)(0xC0U | (ch >> 6));
                out[pos++] = (char)(0x80U | (ch & 0x3FU));
            }
        } else {
            if (pos + 3U < out_sz) {
                out[pos++] = (char)(0xE0U | (ch >> 12));
                out[pos++] = (char)(0x80U | ((ch >> 6) & 0x3FU));
                out[pos++] = (char)(0x80U | (ch & 0x3FU));
            }
        }
    }
    out[pos] = '\0';
    return consumed;
}

static uint16_t guess_format(const char *name, bool is_dir)
{
    if (is_dir) return MTP_FMT_ASSOCIATION;
    const char *dot = name ? strrchr(name, '.') : NULL;
    if (!dot) return MTP_FMT_UNDEFINED;
    if (strcasecmp(dot, ".mp4") == 0) return MTP_FMT_MP4;
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return MTP_FMT_JPEG;
    if (strcasecmp(dot, ".png") == 0) return MTP_FMT_PNG;
    if (strcasecmp(dot, ".txt") == 0 || strcasecmp(dot, ".json") == 0 ||
        strcasecmp(dot, ".py") == 0) return MTP_FMT_TEXT;
    return MTP_FMT_UNDEFINED;
}

static void send_response(mtp_responder_t *m, uint16_t code, uint32_t txid,
                          const uint32_t *params, uint32_t nparams)
{
    uint8_t resp[32];
    uint32_t total = 12U + nparams * 4U;
    wr32(resp + 0, total);
    wr16(resp + 4, MTP_CONT_RESPONSE);
    wr16(resp + 6, code);
    wr32(resp + 8, txid);
    for (uint32_t i = 0; i < nparams && i < 5U; i++) {
        wr32(resp + 12U + i * 4U, params[i]);
    }
    if (m->tx_fn) {
        (void)m->tx_fn(m->tx_ctx, resp, total, true);
    }
}

static void send_data_packet(mtp_responder_t *m, uint16_t opcode, uint32_t txid,
                             const uint8_t *payload, uint32_t payload_len)
{
    uint32_t total = 12U + payload_len;
    if (total <= sizeof(m->tx_buf)) {
        wr32(m->tx_buf + 0, total);
        wr16(m->tx_buf + 4, MTP_CONT_DATA);
        wr16(m->tx_buf + 6, opcode);
        wr32(m->tx_buf + 8, txid);
        if (payload_len && payload != m->tx_buf + 12U) {
            memcpy(m->tx_buf + 12U, payload, payload_len);
        }
        if (m->tx_fn) {
            (void)m->tx_fn(m->tx_ctx, m->tx_buf, total, true);
        }
    }
}

/* ---------- Object handle table ---------- */

static mtp_obj_t *find_obj_by_handle(mtp_responder_t *m, uint32_t handle)
{
    for (uint32_t i = 0; i < m->obj_count; i++) {
        if (m->objs[i].handle == handle) {
            return &m->objs[i];
        }
    }
    return NULL;
}

static mtp_obj_t *find_obj_by_path(mtp_responder_t *m, const char *path)
{
    for (uint32_t i = 0; i < m->obj_count; i++) {
        if (strcmp(m->objs[i].path, path) == 0) {
            return &m->objs[i];
        }
    }
    return NULL;
}

static mtp_obj_t *register_obj(mtp_responder_t *m, uint32_t parent,
                               const char *name, const char *path,
                               bool is_dir, uint32_t size)
{
    mtp_obj_t *ex = find_obj_by_path(m, path);
    if (ex) {
        ex->is_dir = is_dir;
        ex->size = size;
        return ex;
    }
    if (m->obj_count >= MTP_MAX_OBJECTS) {
        return NULL;
    }
    mtp_obj_t *o = &m->objs[m->obj_count++];
    memset(o, 0, sizeof(*o));
    o->handle = m->next_handle++;
    o->parent = parent;
    o->is_dir = is_dir;
    o->size = size;
    snprintf(o->name, sizeof(o->name), "%s", name);
    snprintf(o->path, sizeof(o->path), "%s", path);
    return o;
}

typedef struct {
    mtp_responder_t *m;
    uint32_t         parent_handle;
    const char      *parent_path;
} scan_ctx_t;

static void scan_dir_cb(void *uctx, const char *name, bool is_dir, uint32_t size)
{
    scan_ctx_t *sc = (scan_ctx_t *)uctx;
    char child_path[MTP_MAX_PATH_LEN];
    if (!sc->parent_path || sc->parent_path[0] == '\0' || strcmp(sc->parent_path, "/") == 0) {
        snprintf(child_path, sizeof(child_path), "/%s", name);
    } else {
        snprintf(child_path, sizeof(child_path), "%s/%s", sc->parent_path, name);
    }
    (void)register_obj(sc->m, sc->parent_handle, name, child_path, is_dir, size);
}

static void scan_parent_dir(mtp_responder_t *m, uint32_t parent_handle)
{
    const char *dir_path = "/";
    if (parent_handle != 0U && parent_handle != 0xFFFFFFFFUL) {
        mtp_obj_t *p = find_obj_by_handle(m, parent_handle);
        if (!p || !p->is_dir) {
            return;
        }
        dir_path = p->path;
    }
    if (!m->stor.list_dir) {
        return;
    }
    scan_ctx_t sc = {
        .m = m,
        .parent_handle = (parent_handle == 0xFFFFFFFFUL) ? 0U : parent_handle,
        .parent_path = dir_path,
    };
    (void)m->stor.list_dir(m->stor.sctx, dir_path, scan_dir_cb, &sc);
}

static void scan_all_recursive(mtp_responder_t *m)
{
    scan_parent_dir(m, 0U);
    for (uint32_t i = 0; i < m->obj_count; i++) {
        if (m->objs[i].is_dir) {
            scan_parent_dir(m, m->objs[i].handle);
        }
    }
}

/* ---------- Operation handlers ---------- */

static void handle_get_device_info(mtp_responder_t *m, uint32_t txid)
{
    static const uint16_t ops[] = {
        MTP_OP_GET_DEVICE_INFO, MTP_OP_OPEN_SESSION, MTP_OP_CLOSE_SESSION,
        MTP_OP_GET_STORAGE_IDS, MTP_OP_GET_STORAGE_INFO, MTP_OP_GET_NUM_OBJECTS,
        MTP_OP_GET_OBJECT_HANDLES, MTP_OP_GET_OBJECT_INFO, MTP_OP_GET_OBJECT,
        MTP_OP_DELETE_OBJECT, MTP_OP_SEND_OBJECT_INFO, MTP_OP_SEND_OBJECT,
        MTP_OP_GET_DEV_PROP_DESC, MTP_OP_GET_DEV_PROP_VALUE,
        MTP_OP_GET_PARTIAL_OBJECT, MTP_OP_GET_OBJ_PROPS_SUPP,
        MTP_OP_GET_OBJ_PROP_DESC, MTP_OP_GET_OBJ_PROP_VALUE,
        MTP_OP_SET_OBJ_PROP_VALUE, MTP_OP_GET_OBJ_PROP_LIST,
        MTP_OP_GET_OBJ_REFERENCES,
    };
    static const uint16_t dprops[] = { MTP_DPROP_FRIENDLY_NAME };
    static const uint16_t fmts[] = {
        MTP_FMT_UNDEFINED, MTP_FMT_ASSOCIATION, MTP_FMT_TEXT,
        MTP_FMT_JPEG, MTP_FMT_PNG, MTP_FMT_MP4
    };

    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u16(&pk, 100U);                  /* StandardVersion = 1.00 */
    pk_u32(&pk, 0x00000006UL);          /* MTP VendorExtensionID = Microsoft */
    pk_u16(&pk, 100U);                  /* VendorExtensionVersion */
    pk_str(&pk, "microsoft.com: 1.0;"); /* VendorExtensionDesc */
    pk_u16(&pk, 0U);                    /* FunctionalMode */

    pk_u32(&pk, (uint32_t)(sizeof(ops) / sizeof(ops[0])));
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) pk_u16(&pk, ops[i]);

    pk_u32(&pk, 0U);                    /* EventsSupported */

    pk_u32(&pk, (uint32_t)(sizeof(dprops) / sizeof(dprops[0])));
    for (size_t i = 0; i < sizeof(dprops) / sizeof(dprops[0]); i++) pk_u16(&pk, dprops[i]);

    pk_u32(&pk, 0U);                    /* CaptureFormats */

    pk_u32(&pk, (uint32_t)(sizeof(fmts) / sizeof(fmts[0])));
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) pk_u16(&pk, fmts[i]);

    pk_str(&pk, "Rhodes Island");       /* Manufacturer */
    pk_str(&pk, "ArkEPass FreeRTOS");   /* Model */
    pk_str(&pk, "M5-1.0");              /* DeviceVersion */
    pk_str(&pk, "EPASS-RTOS-0001");     /* SerialNumber */

    send_data_packet(m, MTP_OP_GET_DEVICE_INFO, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_storage_ids(mtp_responder_t *m, uint32_t txid)
{
    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u32(&pk, 1U);
    pk_u32(&pk, MTP_STORAGE_ID_MAIN);
    send_data_packet(m, MTP_OP_GET_STORAGE_IDS, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_storage_info(mtp_responder_t *m, uint32_t txid, uint32_t sid)
{
    if (sid != MTP_STORAGE_ID_MAIN) {
        send_response(m, MTP_RESP_INVALID_STORAGE_ID, txid, NULL, 0);
        return;
    }
    uint64_t total = m->stor.total_bytes ? m->stor.total_bytes(m->stor.sctx) : 0ULL;
    uint64_t freeb = m->stor.free_bytes ? m->stor.free_bytes(m->stor.sctx) : 0ULL;

    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u16(&pk, 0x0003U); /* Fixed RAM / Internal */
    pk_u16(&pk, 0x0002U); /* Generic Hierarchical FS */
    pk_u16(&pk, m->stor.read_only ? 0x0001U : 0x0000U); /* AccessCapability */
    pk_u64(&pk, total);
    pk_u64(&pk, freeb);
    pk_u32(&pk, 0xFFFFFFFFUL); /* FreeSpaceInImages */
    pk_str(&pk, m->stor.label ? m->stor.label : "EPASSDATA");
    pk_str(&pk, "EPASS-VOL-01");

    send_data_packet(m, MTP_OP_GET_STORAGE_INFO, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_object_handles(mtp_responder_t *m, uint32_t txid,
                                      uint32_t sid, uint32_t parent, bool count_only)
{
    if (sid != MTP_STORAGE_ID_MAIN && sid != 0xFFFFFFFFUL) {
        send_response(m, MTP_RESP_INVALID_STORAGE_ID, txid, NULL, 0);
        return;
    }
    if (parent == 0U) {
        scan_all_recursive(m);
    } else if (parent == 0xFFFFFFFFUL) {
        scan_parent_dir(m, 0U);
    } else {
        scan_parent_dir(m, parent);
    }

    uint32_t handles[MTP_MAX_OBJECTS];
    uint32_t cnt = 0;
    for (uint32_t i = 0; i < m->obj_count; i++) {
        bool match = (parent == 0U) ||
                     (parent == 0xFFFFFFFFUL && m->objs[i].parent == 0U) ||
                     (m->objs[i].parent == parent);
        if (match) {
            handles[cnt++] = m->objs[i].handle;
        }
    }

    if (count_only) {
        send_response(m, MTP_RESP_OK, txid, &cnt, 1);
        return;
    }

    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u32(&pk, cnt);
    for (uint32_t i = 0; i < cnt; i++) {
        pk_u32(&pk, handles[i]);
    }
    send_data_packet(m, MTP_OP_GET_OBJECT_HANDLES, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_object_info(mtp_responder_t *m, uint32_t txid, uint32_t handle)
{
    mtp_obj_t *o = find_obj_by_handle(m, handle);
    if (!o) {
        send_response(m, MTP_RESP_INVALID_OBJ_HANDLE, txid, NULL, 0);
        return;
    }
    if (m->stor.stat_path) {
        bool is_d = o->is_dir;
        uint32_t sz = o->size;
        if (m->stor.stat_path(m->stor.sctx, o->path, &is_d, &sz) == 0) {
            o->is_dir = is_d;
            o->size = sz;
        }
    }

    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u32(&pk, MTP_STORAGE_ID_MAIN);
    pk_u16(&pk, guess_format(o->name, o->is_dir));
    pk_u16(&pk, m->stor.read_only ? 1U : 0U); /* ProtectionStatus */
    pk_u32(&pk, o->is_dir ? 0U : o->size);    /* ObjectCompressedSize */
    pk_u16(&pk, 0U);                          /* ThumbFormat */
    pk_u32(&pk, 0U);                          /* ThumbCompressedSize */
    pk_u32(&pk, 0U);                          /* ThumbPixWidth */
    pk_u32(&pk, 0U);                          /* ThumbPixHeight */
    pk_u32(&pk, 0U);                          /* ImagePixWidth */
    pk_u32(&pk, 0U);                          /* ImagePixHeight */
    pk_u32(&pk, 0U);                          /* ImageBitDepth */
    pk_u32(&pk, o->parent);                   /* ParentObject */
    pk_u16(&pk, o->is_dir ? 0x0001U : 0x0000U); /* AssociationType */
    pk_u32(&pk, 0U);                          /* AssociationDesc */
    pk_u32(&pk, 0U);                          /* SequenceNumber */
    pk_str(&pk, o->name);                     /* Filename */
    pk_str(&pk, "");                          /* CaptureDate */
    pk_str(&pk, "");                          /* ModificationDate */
    pk_str(&pk, "");                          /* Keywords */

    send_data_packet(m, MTP_OP_GET_OBJECT_INFO, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_object(mtp_responder_t *m, uint32_t txid, uint32_t handle,
                              uint32_t offset, uint32_t max_bytes, bool partial)
{
    mtp_obj_t *o = find_obj_by_handle(m, handle);
    if (!o || o->is_dir || !m->stor.open_read || !m->stor.read_chunk || !m->stor.close_read) {
        send_response(m, MTP_RESP_INVALID_OBJ_HANDLE, txid, NULL, 0);
        return;
    }
    if (m->stor.stat_path) {
        bool is_d = false;
        uint32_t sz = o->size;
        if (m->stor.stat_path(m->stor.sctx, o->path, &is_d, &sz) == 0) {
            o->size = sz;
        }
    }

    uint32_t send_len = o->size;
    if (partial) {
        if (offset >= o->size) {
            send_len = 0U;
        } else {
            uint32_t avail = o->size - offset;
            send_len = (max_bytes < avail) ? max_bytes : avail;
        }
    } else {
        offset = 0U;
    }

    void *fh = m->stor.open_read(m->stor.sctx, o->path);
    if (!fh) {
        send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
        return;
    }

    /* Skip to offset if partial */
    uint32_t skipped = 0;
    while (skipped < offset) {
        uint32_t step = offset - skipped;
        if (step > sizeof(m->tx_buf)) step = sizeof(m->tx_buf);
        int r = m->stor.read_chunk(m->stor.sctx, fh, m->tx_buf, step);
        if (r <= 0) break;
        skipped += (uint32_t)r;
    }

    /* Stream data container header + file payload in chunks */
    uint16_t op = partial ? MTP_OP_GET_PARTIAL_OBJECT : MTP_OP_GET_OBJECT;
    wr32(m->tx_buf + 0, 12U + send_len);
    wr16(m->tx_buf + 4, MTP_CONT_DATA);
    wr16(m->tx_buf + 6, op);
    wr32(m->tx_buf + 8, txid);

    uint32_t first_chunk = send_len;
    if (first_chunk > sizeof(m->tx_buf) - 12U) {
        first_chunk = sizeof(m->tx_buf) - 12U;
    }
    uint32_t sent = 0;
    if (first_chunk > 0U) {
        int r = m->stor.read_chunk(m->stor.sctx, fh, m->tx_buf + 12U, first_chunk);
        if (r > 0) sent += (uint32_t)r;
    }
    if (m->tx_fn) {
        (void)m->tx_fn(m->tx_ctx, m->tx_buf, 12U + sent, sent >= send_len);
    }

    while (sent < send_len) {
        uint32_t step = send_len - sent;
        if (step > sizeof(m->tx_buf)) step = sizeof(m->tx_buf);
        int r = m->stor.read_chunk(m->stor.sctx, fh, m->tx_buf, step);
        if (r <= 0) break;
        sent += (uint32_t)r;
        if (m->tx_fn) {
            (void)m->tx_fn(m->tx_ctx, m->tx_buf, (uint32_t)r, sent >= send_len);
        }
    }

    m->stor.close_read(m->stor.sctx, fh);
    if (partial) {
        send_response(m, MTP_RESP_OK, txid, &sent, 1);
    } else {
        send_response(m, MTP_RESP_OK, txid, NULL, 0);
    }
}

static void mtp_notify_dirty(mtp_responder_t *m)
{
    if (!m) return;
    m->dirty = false;
    if (m->dirty_cb) {
        m->dirty_cb(m->dirty_ctx);
    }
}

static void handle_delete_object(mtp_responder_t *m, uint32_t txid, uint32_t handle)
{
    if (m->stor.read_only) {
        send_response(m, MTP_RESP_STORE_READ_ONLY, txid, NULL, 0);
        return;
    }
    mtp_obj_t *o = find_obj_by_handle(m, handle);
    if (!o || !m->stor.unlink_path) {
        send_response(m, MTP_RESP_INVALID_OBJ_HANDLE, txid, NULL, 0);
        return;
    }
    if (m->stor.unlink_path(m->stor.sctx, o->path) != 0) {
        send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
        return;
    }
    /* Remove entry from handle table */
    uint32_t idx = (uint32_t)(o - m->objs);
    if (idx + 1U < m->obj_count) {
        memmove(&m->objs[idx], &m->objs[idx + 1U],
                (m->obj_count - idx - 1U) * sizeof(mtp_obj_t));
    }
    m->obj_count--;
    mtp_notify_dirty(m);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_send_object_info_data(mtp_responder_t *m, uint32_t txid,
                                         const uint8_t *payload, uint32_t len)
{
    if (m->stor.read_only) {
        send_response(m, MTP_RESP_STORE_READ_ONLY, txid, NULL, 0);
        return;
    }
    if (len < 53U) {
        send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
        return;
    }
    uint16_t fmt = rd16(payload + 4);
    uint32_t comp_size = rd32(payload + 8);
    uint16_t assoc_type = rd16(payload + 42);
    char fname[MTP_MAX_NAME_LEN];
    (void)dec_str(payload + 52, len - 52U, fname, sizeof(fname));
    if (fname[0] == '\0') {
        send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
        return;
    }

    uint32_t parent_h = (m->pending_parent == 0xFFFFFFFFUL) ? 0U : m->pending_parent;
    const char *parent_path = "";
    if (parent_h != 0U) {
        mtp_obj_t *po = find_obj_by_handle(m, parent_h);
        if (!po || !po->is_dir) {
            send_response(m, MTP_RESP_INVALID_OBJ_HANDLE, txid, NULL, 0);
            return;
        }
        parent_path = po->path;
    }

    char full_path[MTP_MAX_PATH_LEN];
    if (parent_path[0] == '\0' || strcmp(parent_path, "/") == 0) {
        snprintf(full_path, sizeof(full_path), "/%.190s", fname);
    } else {
        snprintf(full_path, sizeof(full_path), "%.95s/%.95s", parent_path, fname);
    }

    bool is_dir = (fmt == MTP_FMT_ASSOCIATION || assoc_type == 0x0001U);
    if (is_dir) {
        if (m->stor.mkdir_path) {
            (void)m->stor.mkdir_path(m->stor.sctx, full_path);
        }
        mtp_obj_t *o = register_obj(m, parent_h, fname, full_path, true, 0U);
        if (!o) {
            send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
            return;
        }
        m->pending_send = false;
        /* Creating a directory alone cannot add a valid operator yet; wait until files arrive */
        uint32_t params[3] = { MTP_STORAGE_ID_MAIN, parent_h, o->handle };
        send_response(m, MTP_RESP_OK, txid, params, 3);
        return;
    }

    mtp_obj_t *o = register_obj(m, parent_h, fname, full_path, false, comp_size);
    if (!o) {
        send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
        return;
    }
    m->pending_send = true;
    m->pending_handle = o->handle;
    m->pending_size = comp_size;
    snprintf(m->pending_path, sizeof(m->pending_path), "%s", full_path);

    uint32_t params[3] = { MTP_STORAGE_ID_MAIN, parent_h, o->handle };
    send_response(m, MTP_RESP_OK, txid, params, 3);
}

static void handle_get_obj_props_supported(mtp_responder_t *m, uint32_t txid)
{
    static const uint16_t props[] = {
        MTP_OPROP_STORAGE_ID, MTP_OPROP_OBJ_FORMAT, MTP_OPROP_PROT_STATUS,
        MTP_OPROP_OBJ_SIZE, MTP_OPROP_OBJ_FILENAME, MTP_OPROP_PARENT_OBJ,
        MTP_OPROP_PERSISTENT_UID, MTP_OPROP_NAME,
    };
    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u32(&pk, (uint32_t)(sizeof(props) / sizeof(props[0])));
    for (size_t i = 0; i < sizeof(props) / sizeof(props[0]); i++) pk_u16(&pk, props[i]);
    send_data_packet(m, MTP_OP_GET_OBJ_PROPS_SUPP, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_obj_prop_desc(mtp_responder_t *m, uint32_t txid, uint32_t prop)
{
    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    pk_u16(&pk, (uint16_t)prop);
    switch (prop) {
        case MTP_OPROP_STORAGE_ID:
        case MTP_OPROP_PARENT_OBJ:
            pk_u16(&pk, 0x0006U); /* UINT32 */
            pk_u8(&pk, 0x00U);    /* GET */
            pk_u32(&pk, 0U);
            break;
        case MTP_OPROP_OBJ_FORMAT:
        case MTP_OPROP_PROT_STATUS:
            pk_u16(&pk, 0x0004U); /* UINT16 */
            pk_u8(&pk, 0x00U);
            pk_u16(&pk, 0U);
            break;
        case MTP_OPROP_OBJ_SIZE:
            pk_u16(&pk, 0x0008U); /* UINT64 */
            pk_u8(&pk, 0x00U);
            pk_u64(&pk, 0ULL);
            break;
        case MTP_OPROP_OBJ_FILENAME:
        case MTP_OPROP_NAME:
            pk_u16(&pk, 0xFFFFU); /* STR */
            pk_u8(&pk, (prop == MTP_OPROP_OBJ_FILENAME) ? 0x01U : 0x00U);
            pk_u8(&pk, 0U);
            break;
        case MTP_OPROP_PERSISTENT_UID:
            pk_u16(&pk, 0x000AU); /* UINT128 */
            pk_u8(&pk, 0x00U);
            pk_u64(&pk, 0ULL);
            pk_u64(&pk, 0ULL);
            break;
        default:
            send_response(m, MTP_RESP_OBJ_PROP_NOT_SUPP, txid, NULL, 0);
            return;
    }
    pk_u32(&pk, 0U); /* GroupCode */
    pk_u8(&pk, 0U);  /* FormFlag */
    send_data_packet(m, MTP_OP_GET_OBJ_PROP_DESC, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void handle_get_obj_prop_value(mtp_responder_t *m, uint32_t txid,
                                      uint32_t handle, uint32_t prop)
{
    mtp_obj_t *o = find_obj_by_handle(m, handle);
    if (!o) {
        send_response(m, MTP_RESP_INVALID_OBJ_HANDLE, txid, NULL, 0);
        return;
    }
    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    switch (prop) {
        case MTP_OPROP_STORAGE_ID:     pk_u32(&pk, MTP_STORAGE_ID_MAIN); break;
        case MTP_OPROP_OBJ_FORMAT:     pk_u16(&pk, guess_format(o->name, o->is_dir)); break;
        case MTP_OPROP_PROT_STATUS:    pk_u16(&pk, m->stor.read_only ? 1U : 0U); break;
        case MTP_OPROP_OBJ_SIZE:       pk_u64(&pk, o->is_dir ? 0ULL : (uint64_t)o->size); break;
        case MTP_OPROP_PARENT_OBJ:     pk_u32(&pk, o->parent); break;
        case MTP_OPROP_OBJ_FILENAME:
        case MTP_OPROP_NAME:           pk_str(&pk, o->name); break;
        case MTP_OPROP_PERSISTENT_UID: pk_u64(&pk, o->handle); pk_u64(&pk, 0x4550415353ULL); break;
        default:
            send_response(m, MTP_RESP_OBJ_PROP_NOT_SUPP, txid, NULL, 0);
            return;
    }
    send_data_packet(m, MTP_OP_GET_OBJ_PROP_VALUE, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void emit_obj_props(mtp_responder_t *m, pack_t *pk, const mtp_obj_t *o,
                           uint32_t prop_code, uint32_t *cnt)
{
    bool all = (prop_code == 0xFFFFFFFFUL || prop_code == 0U);
    uint32_t handle = o->handle;
    if (all || prop_code == MTP_OPROP_STORAGE_ID) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_STORAGE_ID); pk_u16(pk, 0x0006U);
        pk_u32(pk, MTP_STORAGE_ID_MAIN);
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_OBJ_FORMAT) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_OBJ_FORMAT); pk_u16(pk, 0x0004U);
        pk_u16(pk, guess_format(o->name, o->is_dir));
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_PROT_STATUS) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_PROT_STATUS); pk_u16(pk, 0x0004U);
        pk_u16(pk, m->stor.read_only ? 1U : 0U);
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_OBJ_SIZE) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_OBJ_SIZE); pk_u16(pk, 0x0008U);
        pk_u64(pk, o->is_dir ? 0ULL : (uint64_t)o->size);
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_OBJ_FILENAME) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_OBJ_FILENAME); pk_u16(pk, 0xFFFFU);
        pk_str(pk, o->name);
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_PARENT_OBJ) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_PARENT_OBJ); pk_u16(pk, 0x0006U);
        pk_u32(pk, o->parent);
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_PERSISTENT_UID) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_PERSISTENT_UID); pk_u16(pk, 0x000AU);
        pk_u64(pk, (uint64_t)handle);
        pk_u64(pk, 0x4550415353ULL);
        (*cnt)++;
    }
    if (all || prop_code == MTP_OPROP_NAME) {
        pk_u32(pk, handle); pk_u16(pk, MTP_OPROP_NAME); pk_u16(pk, 0xFFFFU);
        pk_str(pk, o->name);
        (*cnt)++;
    }
}

static void handle_get_obj_prop_list(mtp_responder_t *m, uint32_t txid,
                                     uint32_t handle, uint32_t prop_code)
{
    pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
    uint32_t cnt = 0U;
    pk_u32(&pk, 0U); /* placeholder for tuple count */

    if (handle == 0xFFFFFFFFUL) {
        for (uint32_t i = 0; i < m->obj_count; i++) {
            if (pk.pos + 256U >= pk.cap) break;
            emit_obj_props(m, &pk, &m->objs[i], prop_code, &cnt);
        }
    } else {
        mtp_obj_t *o = find_obj_by_handle(m, handle);
        if (!o) {
            send_response(m, MTP_RESP_INVALID_OBJ_HANDLE, txid, NULL, 0);
            return;
        }
        emit_obj_props(m, &pk, o, prop_code, &cnt);
    }

    wr32(m->tx_buf + 12U, cnt);
    send_data_packet(m, MTP_OP_GET_OBJ_PROP_LIST, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
    send_response(m, MTP_RESP_OK, txid, NULL, 0);
}

static void process_command(mtp_responder_t *m, const uint8_t *buf, uint32_t len)
{
    if (len < 12U) return;
    uint16_t code = rd16(buf + 6);
    uint32_t txid = rd32(buf + 8);
    uint32_t p[5] = { 0 };
    uint32_t np = (len - 12U) / 4U;
    if (np > 5U) np = 5U;
    for (uint32_t i = 0; i < np; i++) {
        p[i] = rd32(buf + 12U + i * 4U);
    }

    switch (code) {
        case MTP_OP_GET_DEVICE_INFO:
            handle_get_device_info(m, txid);
            break;
        case MTP_OP_OPEN_SESSION:
            if (m->session_open) {
                send_response(m, MTP_RESP_SESSION_ALREADY_OPEN, txid, &m->session_id, 1);
            } else {
                m->session_open = true;
                m->session_id = p[0] ? p[0] : 1U;
                m->obj_count = 0;
                m->next_handle = 1U;
                scan_parent_dir(m, 0U);
                send_response(m, MTP_RESP_OK, txid, NULL, 0);
            }
            break;
        case MTP_OP_CLOSE_SESSION:
            mtp_responder_reset_session(m);
            send_response(m, MTP_RESP_OK, txid, NULL, 0);
            break;
        case MTP_OP_GET_STORAGE_IDS:
            handle_get_storage_ids(m, txid);
            break;
        case MTP_OP_GET_STORAGE_INFO:
            handle_get_storage_info(m, txid, p[0]);
            break;
        case MTP_OP_GET_NUM_OBJECTS:
            handle_get_object_handles(m, txid, p[0], p[2], true);
            break;
        case MTP_OP_GET_OBJECT_HANDLES:
            handle_get_object_handles(m, txid, p[0], p[2], false);
            break;
        case MTP_OP_GET_OBJECT_INFO:
            handle_get_object_info(m, txid, p[0]);
            break;
        case MTP_OP_GET_OBJECT:
            handle_get_object(m, txid, p[0], 0U, 0xFFFFFFFFUL, false);
            break;
        case MTP_OP_GET_PARTIAL_OBJECT:
            handle_get_object(m, txid, p[0], p[1], p[2], true);
            break;
        case MTP_OP_DELETE_OBJECT:
            handle_delete_object(m, txid, p[0]);
            break;
        case MTP_OP_SEND_OBJECT_INFO:
            m->pending_parent = p[1];
            m->rx_phase = 1U; /* expect data container */
            m->rx_opcode = code;
            m->rx_txid = txid;
            m->rx_expected = 0U;
            m->rx_received = 0U;
            break;
        case MTP_OP_SEND_OBJECT:
            if (!m->pending_send) {
                send_response(m, MTP_RESP_NO_VALID_OBJ_INFO, txid, NULL, 0);
                break;
            }
            if (m->stor.read_only || !m->stor.open_write || !m->stor.write_chunk || !m->stor.close_write) {
                send_response(m, MTP_RESP_STORE_READ_ONLY, txid, NULL, 0);
                break;
            }
            m->rx_file = m->stor.open_write(m->stor.sctx, m->pending_path);
            if (!m->rx_file) {
                send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
                break;
            }
            m->rx_phase = 2U; /* stream file data container */
            m->rx_opcode = code;
            m->rx_txid = txid;
            m->rx_expected = 0U;
            m->rx_received = 0U;
            m->wr_used = 0U;
            m->rx_write_err = false;
            break;
        case MTP_OP_GET_DEV_PROP_DESC:
            if (p[0] == MTP_DPROP_FRIENDLY_NAME) {
                pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
                pk_u16(&pk, MTP_DPROP_FRIENDLY_NAME);
                pk_u16(&pk, 0xFFFFU); /* STR */
                pk_u8(&pk, 0x00U);    /* GET */
                pk_str(&pk, "ArkEPass FreeRTOS");
                pk_str(&pk, "ArkEPass FreeRTOS");
                pk_u8(&pk, 0x00U);
                send_data_packet(m, code, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
                send_response(m, MTP_RESP_OK, txid, NULL, 0);
            } else {
                send_response(m, MTP_RESP_DEV_PROP_NOT_SUPP, txid, NULL, 0);
            }
            break;
        case MTP_OP_GET_DEV_PROP_VALUE:
            if (p[0] == MTP_DPROP_FRIENDLY_NAME) {
                pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
                pk_str(&pk, "ArkEPass FreeRTOS");
                send_data_packet(m, code, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
                send_response(m, MTP_RESP_OK, txid, NULL, 0);
            } else {
                send_response(m, MTP_RESP_DEV_PROP_NOT_SUPP, txid, NULL, 0);
            }
            break;
        case MTP_OP_GET_OBJ_PROPS_SUPP:
            handle_get_obj_props_supported(m, txid);
            break;
        case MTP_OP_GET_OBJ_PROP_DESC:
            handle_get_obj_prop_desc(m, txid, p[0]);
            break;
        case MTP_OP_GET_OBJ_PROP_VALUE:
            handle_get_obj_prop_value(m, txid, p[0], p[1]);
            break;
        case MTP_OP_GET_OBJ_PROP_LIST:
            handle_get_obj_prop_list(m, txid, p[0], p[2]);
            break;
        case MTP_OP_SET_OBJ_PROP_VALUE:
            m->pending_handle = p[0];
            m->pending_parent = p[1]; /* prop code */
            m->rx_phase = 1U;
            m->rx_opcode = code;
            m->rx_txid = txid;
            m->rx_expected = 0U;
            m->rx_received = 0U;
            break;
        case MTP_OP_GET_OBJ_REFERENCES: {
            pack_t pk = { m->tx_buf + 12U, sizeof(m->tx_buf) - 12U, 0 };
            pk_u32(&pk, 0U);
            send_data_packet(m, code, txid, m->tx_buf + 12U, (uint32_t)pk.pos);
            send_response(m, MTP_RESP_OK, txid, NULL, 0);
            break;
        }
        default:
            send_response(m, MTP_RESP_OP_NOT_SUPPORTED, txid, NULL, 0);
            break;
    }
}

void mtp_responder_init(mtp_responder_t *m, const mtp_storage_ops_t *stor,
                        mtp_tx_fn_t tx_fn, void *tx_ctx,
                        mtp_dirty_cb_t dirty_cb, void *dirty_ctx)
{
    memset(m, 0, sizeof(*m));
    if (stor) m->stor = *stor;
    m->tx_fn = tx_fn;
    m->tx_ctx = tx_ctx;
    m->dirty_cb = dirty_cb;
    m->dirty_ctx = dirty_ctx;
    m->next_handle = 1U;
}

void mtp_responder_reset_session(mtp_responder_t *m)
{
    if (!m) return;
    if (m->rx_file && m->stor.close_write) {
        m->stor.close_write(m->stor.sctx, m->rx_file);
        m->rx_file = NULL;
    }
    bool was_dirty = m->dirty;
    m->session_open = false;
    m->session_id = 0;
    m->pending_send = false;
    m->rx_phase = 0;
    m->wr_used = 0U;
    m->rx_write_err = false;
    m->dirty = false;
    if (was_dirty && m->dirty_cb) {
        m->dirty_cb(m->dirty_ctx);
    }
}

bool mtp_responder_is_busy(const mtp_responder_t *m)
{
    if (!m) return false;
    return m->pending_send || m->rx_phase != 0U || m->rx_file != NULL;
}

uint32_t mtp_responder_next_rx_size(const mtp_responder_t *m, uint32_t max_buf, uint32_t ep_mps)
{
    if (ep_mps == 0U) ep_mps = 64U;
    if (max_buf < ep_mps) return max_buf;
    if (!m || m->rx_phase == 0U || m->rx_expected == 0U) {
        return ep_mps;
    }
    if (m->rx_received >= m->rx_expected) {
        return ep_mps;
    }
    uint32_t rem = m->rx_expected - m->rx_received;
    return (rem > max_buf) ? max_buf : rem;
}

static bool mtp_flush_wr_buf(mtp_responder_t *m)
{
    if (!m || m->wr_used == 0U) return !m || !m->rx_write_err;
    if (m->rx_write_err || !m->rx_file || !m->stor.write_chunk) {
        m->wr_used = 0U;
        m->rx_write_err = true;
        return false;
    }
    int written = m->stor.write_chunk(m->stor.sctx, m->rx_file, m->wr_buf, m->wr_used);
    bool ok = (written == (int)m->wr_used);
    m->wr_used = 0U;
    if (!ok) {
        m->rx_write_err = true;
    }
    return ok;
}

void mtp_responder_on_rx(mtp_responder_t *m, const uint8_t *buf, uint32_t len)
{
    if (!m || !buf || len == 0U) return;

    if (m->rx_phase == 0U) {
        if (len >= 12U && rd16(buf + 4) == MTP_CONT_COMMAND) {
            process_command(m, buf, len);
        }
        return;
    }

    const uint8_t *data = buf;
    uint32_t dlen = len;

    if (m->rx_expected == 0U) {
        if (len < 12U || rd16(buf + 4) != MTP_CONT_DATA) {
            m->rx_phase = 0U;
            send_response(m, MTP_RESP_GENERAL_ERROR, m->rx_txid, NULL, 0);
            return;
        }
        uint32_t total = rd32(buf + 0);
        m->rx_expected = (total >= 12U) ? (total - 12U) : 0U;
        m->rx_received = 0U;
        data = buf + 12U;
        dlen = len - 12U;
    }

    if (m->rx_phase == 1U) {
        uint32_t room = (uint32_t)sizeof(m->data_buf) - m->rx_received;
        uint32_t copy = (dlen < room) ? dlen : room;
        if (copy > 0U) {
            memcpy(m->data_buf + m->rx_received, data, copy);
        }
        m->rx_received += dlen;
        if (m->rx_received >= m->rx_expected) {
            uint16_t op = m->rx_opcode;
            uint32_t txid = m->rx_txid;
            uint32_t plen = (m->rx_expected <= sizeof(m->data_buf))
                            ? m->rx_expected : (uint32_t)sizeof(m->data_buf);
            m->rx_phase = 0U;
            if (op == MTP_OP_SEND_OBJECT_INFO) {
                handle_send_object_info_data(m, txid, m->data_buf, plen);
            } else if (op == MTP_OP_SET_OBJ_PROP_VALUE &&
                       m->pending_parent == MTP_OPROP_OBJ_FILENAME) {
                char newname[MTP_MAX_NAME_LEN];
                (void)dec_str(m->data_buf, plen, newname, sizeof(newname));
                mtp_obj_t *o = find_obj_by_handle(m, m->pending_handle);
                if (o && newname[0] && m->stor.rename_path) {
                    char newpath[MTP_MAX_PATH_LEN];
                    const char *slash = strrchr(o->path, '/');
                    if (slash && slash > o->path) {
                        size_t dsz = (size_t)(slash - o->path);
                        if (dsz >= sizeof(newpath) - 2U) dsz = sizeof(newpath) - 2U;
                        memcpy(newpath, o->path, dsz);
                        snprintf(newpath + dsz, sizeof(newpath) - dsz, "/%s", newname);
                    } else {
                        snprintf(newpath, sizeof(newpath), "/%s", newname);
                    }
                    if (m->stor.rename_path(m->stor.sctx, o->path, newpath) == 0) {
                        snprintf(o->name, sizeof(o->name), "%s", newname);
                        snprintf(o->path, sizeof(o->path), "%s", newpath);
                        mtp_notify_dirty(m);
                        send_response(m, MTP_RESP_OK, txid, NULL, 0);
                    } else {
                        send_response(m, MTP_RESP_GENERAL_ERROR, txid, NULL, 0);
                    }
                } else {
                    send_response(m, MTP_RESP_OBJ_PROP_NOT_SUPP, txid, NULL, 0);
                }
            } else {
                send_response(m, MTP_RESP_OK, txid, NULL, 0);
            }
        }
        return;
    }

    if (m->rx_phase == 2U) {
        uint32_t rem = (m->rx_expected > m->rx_received) ? (m->rx_expected - m->rx_received) : 0U;
        uint32_t wlen = (dlen < rem) ? dlen : rem;
        if (wlen > 0U && !m->rx_write_err) {
            const uint8_t *src = data;
            uint32_t left = wlen;
            while (left > 0U && !m->rx_write_err) {
                uint32_t space = (uint32_t)sizeof(m->wr_buf) - m->wr_used;
                uint32_t take = (left < space) ? left : space;
                memcpy(m->wr_buf + m->wr_used, src, take);
                m->wr_used += take;
                src += take;
                left -= take;
                if (m->wr_used == sizeof(m->wr_buf)) {
                    (void)mtp_flush_wr_buf(m);
                }
            }
        }
        m->rx_received += dlen;
        if (m->rx_received >= m->rx_expected) {
            if (!m->rx_write_err && m->wr_used > 0U) {
                (void)mtp_flush_wr_buf(m);
            }
            m->wr_used = 0U;
            if (m->rx_file && m->stor.close_write) {
                m->stor.close_write(m->stor.sctx, m->rx_file);
                m->rx_file = NULL;
            }
            bool had_err = m->rx_write_err;
            m->rx_write_err = false;
            m->pending_send = false;
            m->rx_phase = 0U;
            if (had_err) {
                if (m->stor.unlink_path && m->pending_path[0]) {
                    (void)m->stor.unlink_path(m->stor.sctx, m->pending_path);
                }
                mtp_obj_t *o = find_obj_by_handle(m, m->pending_handle);
                if (o) {
                    uint32_t idx = (uint32_t)(o - m->objs);
                    if (idx + 1U < m->obj_count) {
                        memmove(&m->objs[idx], &m->objs[idx + 1U],
                                (m->obj_count - idx - 1U) * sizeof(mtp_obj_t));
                    }
                    m->obj_count--;
                }
                send_response(m, MTP_RESP_GENERAL_ERROR, m->rx_txid, NULL, 0);
            } else {
                mtp_obj_t *o = find_obj_by_handle(m, m->pending_handle);
                if (o) o->size = m->rx_expected;
                mtp_notify_dirty(m);
                send_response(m, MTP_RESP_OK, m->rx_txid, NULL, 0);
            }
        }
    }
}

/* ============================================================================
 * Built-in RAM virtual storage (used for host unit tests & ro-NAND RAM mode)
 * ============================================================================ */

#define RAM_MAX_NODES   32U
#define RAM_CAP_BYTES   (1024U * 1024U)

typedef struct {
    bool     used;
    bool     is_dir;
    char     path[MTP_MAX_PATH_LEN];
    uint8_t *data;
    uint32_t size;
    uint32_t cap;
} ram_node_t;

typedef struct {
    ram_node_t *node;
    uint32_t    pos;
} ram_fh_t;

static ram_node_t s_ram_nodes[RAM_MAX_NODES];
static uint32_t   s_ram_used_bytes = 0;

static ram_node_t *ram_find(const char *path)
{
    for (uint32_t i = 0; i < RAM_MAX_NODES; i++) {
        if (s_ram_nodes[i].used && strcmp(s_ram_nodes[i].path, path) == 0) {
            return &s_ram_nodes[i];
        }
    }
    return NULL;
}

static ram_node_t *ram_alloc_node(const char *path, bool is_dir)
{
    ram_node_t *ex = ram_find(path);
    if (ex) return ex;
    for (uint32_t i = 0; i < RAM_MAX_NODES; i++) {
        if (!s_ram_nodes[i].used) {
            memset(&s_ram_nodes[i], 0, sizeof(s_ram_nodes[i]));
            s_ram_nodes[i].used = true;
            s_ram_nodes[i].is_dir = is_dir;
            snprintf(s_ram_nodes[i].path, sizeof(s_ram_nodes[i].path), "%s", path);
            return &s_ram_nodes[i];
        }
    }
    return NULL;
}

static uint64_t ram_total(void *sctx) { (void)sctx; return RAM_CAP_BYTES; }
static uint64_t ram_free(void *sctx)
{
    (void)sctx;
    return (s_ram_used_bytes < RAM_CAP_BYTES) ? (RAM_CAP_BYTES - s_ram_used_bytes) : 0ULL;
}

static int ram_list_dir(void *sctx, const char *dir_path,
                        void (*cb)(void *uctx, const char *name, bool is_dir, uint32_t size),
                        void *uctx)
{
    (void)sctx;
    size_t dlen = strlen(dir_path);
    bool is_root = (dlen == 0U || strcmp(dir_path, "/") == 0);
    for (uint32_t i = 0; i < RAM_MAX_NODES; i++) {
        if (!s_ram_nodes[i].used) continue;
        const char *p = s_ram_nodes[i].path;
        if (is_root) {
            if (p[0] == '/' && strchr(p + 1, '/') == NULL && p[1] != '\0') {
                cb(uctx, p + 1, s_ram_nodes[i].is_dir, s_ram_nodes[i].size);
            }
        } else {
            if (strncmp(p, dir_path, dlen) == 0 && p[dlen] == '/' &&
                strchr(p + dlen + 1, '/') == NULL && p[dlen + 1] != '\0') {
                cb(uctx, p + dlen + 1, s_ram_nodes[i].is_dir, s_ram_nodes[i].size);
            }
        }
    }
    return 0;
}

static int ram_stat(void *sctx, const char *path, bool *is_dir, uint32_t *size)
{
    (void)sctx;
    ram_node_t *n = ram_find(path);
    if (!n) return -1;
    if (is_dir) *is_dir = n->is_dir;
    if (size) *size = n->size;
    return 0;
}

static int ram_mkdir(void *sctx, const char *path)
{
    (void)sctx;
    return ram_alloc_node(path, true) ? 0 : -1;
}

static int ram_unlink(void *sctx, const char *path)
{
    (void)sctx;
    ram_node_t *n = ram_find(path);
    if (!n) return -1;
    if (n->data) {
        if (s_ram_used_bytes >= n->cap) s_ram_used_bytes -= n->cap;
        free(n->data);
    }
    memset(n, 0, sizeof(*n));
    return 0;
}

static int ram_rename(void *sctx, const char *old_path, const char *new_path)
{
    (void)sctx;
    ram_node_t *n = ram_find(old_path);
    if (!n) return -1;
    snprintf(n->path, sizeof(n->path), "%s", new_path);
    return 0;
}

static void *ram_open_read(void *sctx, const char *path)
{
    (void)sctx;
    ram_node_t *n = ram_find(path);
    if (!n || n->is_dir) return NULL;
    ram_fh_t *fh = (ram_fh_t *)calloc(1, sizeof(*fh));
    if (!fh) return NULL;
    fh->node = n;
    fh->pos = 0;
    return fh;
}

static int ram_read_chunk(void *sctx, void *h, uint8_t *buf, uint32_t len)
{
    (void)sctx;
    ram_fh_t *fh = (ram_fh_t *)h;
    if (!fh || !fh->node || fh->pos >= fh->node->size) return 0;
    uint32_t rem = fh->node->size - fh->pos;
    uint32_t n = (len < rem) ? len : rem;
    memcpy(buf, fh->node->data + fh->pos, n);
    fh->pos += n;
    return (int)n;
}

static void ram_close_read(void *sctx, void *h) { (void)sctx; free(h); }

static void *ram_open_write(void *sctx, const char *path)
{
    (void)sctx;
    ram_node_t *n = ram_alloc_node(path, false);
    if (!n) return NULL;
    if (n->data) {
        if (s_ram_used_bytes >= n->cap) s_ram_used_bytes -= n->cap;
        free(n->data);
        n->data = NULL;
        n->cap = 0;
        n->size = 0;
    }
    ram_fh_t *fh = (ram_fh_t *)calloc(1, sizeof(*fh));
    if (!fh) return NULL;
    fh->node = n;
    return fh;
}

static int ram_write_chunk(void *sctx, void *h, const uint8_t *buf, uint32_t len)
{
    (void)sctx;
    ram_fh_t *fh = (ram_fh_t *)h;
    if (!fh || !fh->node) return -1;
    ram_node_t *n = fh->node;
    if (n->size + len > n->cap) {
        uint32_t new_cap = n->cap ? n->cap * 2U : 4096U;
        while (new_cap < n->size + len) new_cap *= 2U;
        if (s_ram_used_bytes - n->cap + new_cap > RAM_CAP_BYTES) return -1;
        uint8_t *nd = (uint8_t *)realloc(n->data, new_cap);
        if (!nd) return -1;
        s_ram_used_bytes = s_ram_used_bytes - n->cap + new_cap;
        n->data = nd;
        n->cap = new_cap;
    }
    memcpy(n->data + n->size, buf, len);
    n->size += len;
    return (int)len;
}

static void ram_close_write(void *sctx, void *h) { (void)sctx; free(h); }

void mtp_ram_storage_reset(void)
{
    for (uint32_t i = 0; i < RAM_MAX_NODES; i++) {
        if (s_ram_nodes[i].used && s_ram_nodes[i].data) {
            free(s_ram_nodes[i].data);
        }
    }
    memset(s_ram_nodes, 0, sizeof(s_ram_nodes));
    s_ram_used_bytes = 0;

    (void)ram_alloc_node("/assets", true);
    (void)ram_alloc_node("/apps", true);
    (void)ram_alloc_node("/dispimg", true);
    ram_node_t *rd = ram_alloc_node("/README.txt", false);
    if (rd) {
        static const char msg[] =
            "ArkEPass FreeRTOS Milestone 5 MTP RAM Volume\r\n"
            "Upload files here or insert a FAT32 TF card for persistent storage.\r\n";
        uint32_t l = (uint32_t)(sizeof(msg) - 1U);
        rd->data = (uint8_t *)malloc(l);
        if (rd->data) {
            memcpy(rd->data, msg, l);
            rd->size = l;
            rd->cap = l;
            s_ram_used_bytes += l;
        }
    }
}

void mtp_ram_storage_init(mtp_storage_ops_t *out_ops)
{
    if (!s_ram_nodes[0].used) {
        mtp_ram_storage_reset();
    }
    memset(out_ops, 0, sizeof(*out_ops));
    out_ops->label = "EPASS-RAM";
    out_ops->read_only = false;
    out_ops->total_bytes = ram_total;
    out_ops->free_bytes = ram_free;
    out_ops->list_dir = ram_list_dir;
    out_ops->stat_path = ram_stat;
    out_ops->mkdir_path = ram_mkdir;
    out_ops->unlink_path = ram_unlink;
    out_ops->rename_path = ram_rename;
    out_ops->open_read = ram_open_read;
    out_ops->read_chunk = ram_read_chunk;
    out_ops->close_read = ram_close_read;
    out_ops->open_write = ram_open_write;
    out_ops->write_chunk = ram_write_chunk;
    out_ops->close_write = ram_close_write;
}

#ifndef EPASS_HOST_TEST
#include "diskio.h"
/* ============================================================================
 * FatFs storage backend (0:/ SD card or 1:/ NAND data volume)
 * ============================================================================ */

typedef struct {
    char root[16];
} fatfs_stor_ctx_t;

static fatfs_stor_ctx_t s_fatfs_ctx;

static void ff_sync_drive(const fatfs_stor_ctx_t *c)
{
    BYTE pdrv = (c && c->root[0] == '1') ? 1U : 0U;
    (void)disk_ioctl(pdrv, CTRL_SYNC, NULL);
}

static void make_ff_path(const fatfs_stor_ctx_t *ctx, const char *vpath, char *out, size_t sz)
{
    if (!vpath || vpath[0] == '\0' || strcmp(vpath, "/") == 0) {
        snprintf(out, sz, "%s", ctx->root);
    } else if (vpath[0] == '/') {
        snprintf(out, sz, "%s%s", ctx->root, vpath);
    } else {
        snprintf(out, sz, "%s/%s", ctx->root, vpath);
    }
}

static uint64_t ff_total(void *sctx)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    FATFS *fs = NULL;
    DWORD fcl = 0;
    if (f_getfree(c->root, &fcl, &fs) != FR_OK || !fs) return 0ULL;
    uint64_t ss = (c->root[0] == '1') ? 2048ULL : 512ULL;
    return (uint64_t)(fs->n_fatent - 2U) * (uint64_t)fs->csize * ss;
}

static uint64_t ff_free(void *sctx)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    FATFS *fs = NULL;
    DWORD fcl = 0;
    if (f_getfree(c->root, &fcl, &fs) != FR_OK || !fs) return 0ULL;
    uint64_t ss = (c->root[0] == '1') ? 2048ULL : 512ULL;
    return (uint64_t)fcl * (uint64_t)fs->csize * ss;
}

static int ff_list_dir(void *sctx, const char *dir_path,
                       void (*cb)(void *uctx, const char *name, bool is_dir, uint32_t size),
                       void *uctx)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char p[256];
    make_ff_path(c, dir_path, p, sizeof(p));
    DIR dir;
    if (f_opendir(&dir, p) != FR_OK) return -1;
    FILINFO fno;
    while (f_readdir(&dir, &fno) == FR_OK && fno.fname[0] != '\0') {
        if (fno.fname[0] == '.') continue;
        cb(uctx, fno.fname, (fno.fattrib & AM_DIR) != 0, (uint32_t)fno.fsize);
    }
    f_closedir(&dir);
    return 0;
}

static int ff_stat(void *sctx, const char *path, bool *is_dir, uint32_t *size)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char p[256];
    make_ff_path(c, path, p, sizeof(p));
    FILINFO fno;
    if (f_stat(p, &fno) != FR_OK) return -1;
    if (is_dir) *is_dir = (fno.fattrib & AM_DIR) != 0;
    if (size) *size = (uint32_t)fno.fsize;
    return 0;
}

static int ff_mkdir(void *sctx, const char *path)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char p[256];
    make_ff_path(c, path, p, sizeof(p));
    FRESULT fr = f_mkdir(p);
    if (fr == FR_OK) ff_sync_drive(c);
    return (fr == FR_OK || fr == FR_EXIST) ? 0 : -1;
}

static int ff_unlink(void *sctx, const char *path)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char p[256];
    make_ff_path(c, path, p, sizeof(p));
    epass_storage_will_modify_path(p);
    FRESULT fr = f_unlink(p);
    if (fr == FR_OK) {
        ff_sync_drive(c);
        vfs_storage_invalidate_free_cache();
    }
    return (fr == FR_OK) ? 0 : -1;
}

static int ff_rename(void *sctx, const char *old_path, const char *new_path)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char po[256], pn[256];
    make_ff_path(c, old_path, po, sizeof(po));
    make_ff_path(c, new_path, pn, sizeof(pn));
    epass_storage_will_modify_path(po);
    epass_storage_will_modify_path(pn);
    FRESULT fr = f_rename(po, pn);
    if (fr == FR_OK) ff_sync_drive(c);
    return (fr == FR_OK) ? 0 : -1;
}

static void *ff_open_read(void *sctx, const char *path)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char p[256];
    make_ff_path(c, path, p, sizeof(p));
    FIL *fp = (FIL *)calloc(1, sizeof(FIL));
    if (!fp) return NULL;
    if (f_open(fp, p, FA_READ) != FR_OK) {
        free(fp);
        return NULL;
    }
    return fp;
}

static int ff_read_chunk(void *sctx, void *h, uint8_t *buf, uint32_t len)
{
    (void)sctx;
    UINT br = 0;
    if (f_read((FIL *)h, buf, len, &br) != FR_OK) return -1;
    return (int)br;
}

static void ff_close_read(void *sctx, void *h)
{
    (void)sctx;
    if (h) { f_close((FIL *)h); free(h); }
}

static void *ff_open_write(void *sctx, const char *path)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    char p[256];
    make_ff_path(c, path, p, sizeof(p));
    epass_storage_will_modify_path(p);
    FIL *fp = (FIL *)calloc(1, sizeof(FIL));
    if (!fp) return NULL;
    if (f_open(fp, p, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        free(fp);
        return NULL;
    }
    return fp;
}

static int ff_write_chunk(void *sctx, void *h, const uint8_t *buf, uint32_t len)
{
    (void)sctx;
    UINT bw = 0;
    if (f_write((FIL *)h, buf, len, &bw) != FR_OK) return -1;
    return (int)bw;
}

static void ff_close_write(void *sctx, void *h)
{
    const fatfs_stor_ctx_t *c = (const fatfs_stor_ctx_t *)sctx;
    if (h) {
        (void)f_sync((FIL *)h);
        (void)f_close((FIL *)h);
        free(h);
        ff_sync_drive(c);
        vfs_storage_invalidate_free_cache();
    }
}

void mtp_fatfs_storage_init(mtp_storage_ops_t *out_ops, const char *root_prefix,
                            const char *label, bool read_only)
{
    snprintf(s_fatfs_ctx.root, sizeof(s_fatfs_ctx.root), "%s", root_prefix);
    memset(out_ops, 0, sizeof(*out_ops));
    out_ops->label = label;
    out_ops->read_only = read_only;
    out_ops->total_bytes = ff_total;
    out_ops->free_bytes = ff_free;
    out_ops->list_dir = ff_list_dir;
    out_ops->stat_path = ff_stat;
    out_ops->mkdir_path = ff_mkdir;
    out_ops->unlink_path = ff_unlink;
    out_ops->rename_path = ff_rename;
    out_ops->open_read = ff_open_read;
    out_ops->read_chunk = ff_read_chunk;
    out_ops->close_read = ff_close_read;
    out_ops->open_write = ff_open_write;
    out_ops->write_chunk = ff_write_chunk;
    out_ops->close_write = ff_close_write;
    out_ops->sctx = &s_fatfs_ctx;
}
#endif
