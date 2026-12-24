#ifndef USB_MTP_RESPONDER_H
#define USB_MTP_RESPONDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MTP_STORAGE_ID_MAIN     0x00010001UL
#define MTP_MAX_OBJECTS         256U
#define MTP_MAX_PATH_LEN        192U
#define MTP_MAX_NAME_LEN        96U
#define MTP_WRITE_BUF_SIZE      8192U

/* Pluggable transport callback (CherryUSB bulk IN on ARM, loopback buffer on host test) */
typedef int (*mtp_tx_fn_t)(void *ctx, const uint8_t *data, uint32_t len, bool end_of_transfer);
typedef void (*mtp_dirty_cb_t)(void *ctx);

/* Pluggable storage backend (FatFs or RAM VFS) */
typedef struct {
    const char *label;
    bool        read_only;
    uint64_t  (*total_bytes)(void *sctx);
    uint64_t  (*free_bytes)(void *sctx);
    /* Enumerate direct children of dir_path ("" or "/" for root) */
    int       (*list_dir)(void *sctx, const char *dir_path,
                          void (*cb)(void *uctx, const char *name, bool is_dir, uint32_t size),
                          void *uctx);
    int       (*stat_path)(void *sctx, const char *path, bool *is_dir, uint32_t *size);
    int       (*mkdir_path)(void *sctx, const char *path);
    int       (*unlink_path)(void *sctx, const char *path);
    int       (*rename_path)(void *sctx, const char *old_path, const char *new_path);
    void     *(*open_read)(void *sctx, const char *path);
    int       (*read_chunk)(void *sctx, void *fh, uint8_t *buf, uint32_t len);
    void      (*close_read)(void *sctx, void *fh);
    void     *(*open_write)(void *sctx, const char *path);
    int       (*write_chunk)(void *sctx, void *fh, const uint8_t *buf, uint32_t len);
    void      (*close_write)(void *sctx, void *fh);
    void      *sctx;
} mtp_storage_ops_t;

typedef struct {
    uint32_t handle;
    uint32_t parent;
    bool     is_dir;
    uint32_t size;
    char     name[MTP_MAX_NAME_LEN];
    char     path[MTP_MAX_PATH_LEN];
} mtp_obj_t;

typedef struct {
    mtp_storage_ops_t stor;
    mtp_tx_fn_t       tx_fn;
    void             *tx_ctx;
    mtp_dirty_cb_t    dirty_cb;
    void             *dirty_ctx;

    bool              session_open;
    uint32_t          session_id;
    bool              dirty;

    mtp_obj_t         objs[MTP_MAX_OBJECTS];
    uint32_t          obj_count;
    uint32_t          next_handle;

    /* Pending SendObjectInfo -> SendObject state */
    bool              pending_send;
    uint32_t          pending_handle;
    uint32_t          pending_parent;
    uint32_t          pending_size;
    char              pending_path[MTP_MAX_PATH_LEN];

    /* Active bulk OUT reception state */
    uint8_t           rx_phase;       /* 0=idle/cmd, 1=data_buf, 2=data_file */
    uint16_t          rx_opcode;
    uint32_t          rx_txid;
    uint32_t          rx_expected;
    uint32_t          rx_received;
    void             *rx_file;
    bool              rx_write_err;
    uint8_t           data_buf[2048];

    /* Sector-aligned write coalescing buffer (avoids 12B MTP header misalignment RMW) */
    uint8_t           wr_buf[MTP_WRITE_BUF_SIZE];
    uint32_t          wr_used;

    /* Scratch TX buffer */
    uint8_t           tx_buf[4096];
} mtp_responder_t;

void mtp_responder_init(mtp_responder_t *m, const mtp_storage_ops_t *stor,
                        mtp_tx_fn_t tx_fn, void *tx_ctx,
                        mtp_dirty_cb_t dirty_cb, void *dirty_ctx);
void mtp_responder_reset_session(mtp_responder_t *m);
bool mtp_responder_is_busy(const mtp_responder_t *m);
uint32_t mtp_responder_next_rx_size(const mtp_responder_t *m, uint32_t max_buf, uint32_t ep_mps);
void mtp_responder_on_rx(mtp_responder_t *m, const uint8_t *buf, uint32_t len);

/* Built-in RAM storage backend (for host tests & no-SD/ro-NAND mode) */
void mtp_ram_storage_init(mtp_storage_ops_t *out_ops);
void mtp_ram_storage_reset(void);

#ifndef EPASS_HOST_TEST
/* FatFs storage backend (0:/ SD or 1:/ NAND) */
void mtp_fatfs_storage_init(mtp_storage_ops_t *out_ops, const char *root_prefix,
                            const char *label, bool read_only);
#endif

#ifdef __cplusplus
}
#endif

#endif /* USB_MTP_RESPONDER_H */
