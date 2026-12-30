#ifndef USB_EPM_RESPONDER_H
#define USB_EPM_RESPONDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPM_MAGIC              0x45504153U /* 'EPAS' LE ("SAPE" on wire) */
#define EPM_VERSION            1U
#define EPM_HEADER_SIZE        24U
#define EPM_MAX_KV             32U
#define EPM_MAX_UPLOAD_SESS    4U
#define EPM_MAX_RX_PAYLOAD     (4U * 1024U * 1024U)
#define EPM_MAX_PATH_LEN       256U

typedef enum {
    EPM_MSG_HELLO              = 1,
    EPM_MSG_STATUS             = 2,
    EPM_MSG_ERROR              = 3,
    EPM_MSG_FILE_PUT_BEGIN     = 10,
    EPM_MSG_FILE_PUT_CHUNK     = 11,
    EPM_MSG_FILE_PUT_END       = 12,
    EPM_MSG_FILE_GET           = 13,
    EPM_MSG_FILE_LIST          = 14,
    EPM_MSG_FILE_DELETE        = 15,
    EPM_MSG_FILE_RENAME        = 16,
    EPM_MSG_FILE_MKDIR         = 17,
    EPM_MSG_FILE_STAT          = 18,
    EPM_MSG_COMMAND_EXEC       = 20,
    EPM_MSG_COMMAND_RESULT     = 21,
    EPM_MSG_DEVINFO            = 30,
    EPM_MSG_SCREEN_FRAME       = 31,
} epm_msg_type_t;

typedef struct {
    bool     sd_mounted;
    uint64_t nand_total_bytes;
    uint64_t nand_free_bytes;
    uint64_t sd_total_bytes;
    uint64_t sd_free_bytes;
} epm_storage_info_t;

typedef struct {
    bool     is_dir;
    uint64_t size;
} epm_stat_t;

typedef int (*epm_tx_fn_t)(void *ctx, const uint8_t *data, uint32_t len);
typedef void (*epm_dirty_cb_t)(void *ctx);
typedef uint64_t (*epm_now_ms_fn_t)(void *ctx);
typedef int (*epm_exec_fn_t)(void *ctx, const char *cmd,
                             char *out_buf, size_t out_cap, size_t *out_len);
typedef int (*epm_screen_frame_fn_t)(void *ctx, uint8_t *out_buf, size_t out_cap,
                                     uint32_t max_w, uint32_t max_h,
                                     uint32_t *out_w, uint32_t *out_h);

typedef void (*epm_list_entry_cb_t)(void *uctx, const char *name, bool is_dir);

/* Pluggable storage backend (FatFs on ARM, RAM/POSIX mock in host tests) */
typedef struct {
    void     *sctx;
    void    (*get_info)(void *sctx, epm_storage_info_t *out);
    int     (*list_dir)(void *sctx, const char *norm_rel, epm_list_entry_cb_t cb, void *uctx);
    int     (*stat_path)(void *sctx, const char *norm_rel, epm_stat_t *out);
    int     (*mkdir_path)(void *sctx, const char *norm_rel, bool parents);
    int     (*delete_path)(void *sctx, const char *norm_rel);
    int     (*rename_path)(void *sctx, const char *from_rel, const char *to_rel);
    void   *(*open_read)(void *sctx, const char *norm_rel, uint64_t *out_size);
    int     (*read_at)(void *sctx, void *fh, uint64_t offset, uint8_t *buf, uint32_t len);
    void    (*close_read)(void *sctx, void *fh);
    void   *(*open_write)(void *sctx, const char *norm_rel);
    int     (*write_chunk)(void *sctx, void *fh, const uint8_t *buf, uint32_t len);
    int     (*close_write)(void *sctx, void *fh);
    void    (*unlink_file)(void *sctx, const char *norm_rel);
} epm_storage_ops_t;

typedef struct {
    bool     used;
    uint32_t transfer_id;
    char     final_rel[EPM_MAX_PATH_LEN];
    char     temp_rel[EPM_MAX_PATH_LEN + 8];
    void    *fh;
    uint64_t bytes_written;
} epm_upload_session_t;

typedef struct {
    epm_storage_ops_t    stor;
    epm_tx_fn_t          tx_fn;
    void                *tx_ctx;
    epm_dirty_cb_t       dirty_cb;
    void                *dirty_ctx;
    epm_exec_fn_t        exec_fn;
    void                *exec_ctx;
    epm_now_ms_fn_t      now_ms_fn;
    void                *now_ms_ctx;

    uint8_t             *rx_buf;
    size_t               rx_size;
    size_t               rx_cap;
    uint64_t             rx_last_ms;

    epm_upload_session_t uploads[EPM_MAX_UPLOAD_SESS];
    uint64_t             last_mut_ms;
    volatile bool        busy;
    bool                 dirty;

    epm_screen_frame_fn_t frame_fn;
    void                 *frame_ctx;
    uint8_t              *frame_buf;
    size_t                frame_buf_cap;
    uint32_t              frame_seq;
} epm_responder_t;

uint32_t epm_crc32_update(uint32_t crc_state, const uint8_t *data, size_t len);
uint32_t epm_crc32_final(uint32_t crc_state);
uint32_t epm_crc32(const uint8_t *data, size_t len);

void epm_responder_init(epm_responder_t *r,
                        const epm_storage_ops_t *stor,
                        epm_tx_fn_t tx_fn, void *tx_ctx,
                        epm_dirty_cb_t dirty_cb, void *dirty_ctx,
                        epm_exec_fn_t exec_fn, void *exec_ctx,
                        epm_now_ms_fn_t now_ms_fn, void *now_ms_ctx);
void epm_responder_reset(epm_responder_t *r);
void epm_responder_deinit(epm_responder_t *r);
void epm_responder_set_screen_frame_cb(epm_responder_t *r,
                                       epm_screen_frame_fn_t fn, void *ctx);
bool epm_responder_has_active_upload(const epm_responder_t *r);
bool epm_responder_is_busy(const epm_responder_t *r);
uint32_t epm_responder_next_rx_size(const epm_responder_t *r, uint32_t max_buf, uint32_t ep_mps);

/* Feed incoming Bulk OUT bytes; parses and responds to all complete frames. */
void epm_responder_on_rx(epm_responder_t *r, const uint8_t *data, uint32_t len);

#ifndef EPASS_HOST_TEST
/* Built-in FatFs storage backend mapping "" / "assets/..." -> 1:/ and "sd/..." -> 0:/ */
void epm_fatfs_storage_init(epm_storage_ops_t *out_ops);
#endif

#ifdef __cplusplus
}
#endif

#endif /* USB_EPM_RESPONDER_H */
