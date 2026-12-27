#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fido_vault.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ArkEPass CTAPHID + CTAP2 (FIDO2) + U2F (CTAP1) Protocol Engine
 * Callback-driven, zero dynamic allocations during packet processing, 100% host-testable.
 */

#define FIDO_HID_PACKET_LEN        64U
#define FIDO_CTAP_MAX_MSG          1536U
#define FIDO_CTAPHID_BROADCAST_CID 0xFFFFFFFFUL

/* CTAPHID commands (7-bit without INIT bit 0x80) */
#define FIDO_HID_CMD_PING          0x01U
#define FIDO_HID_CMD_MSG           0x03U
#define FIDO_HID_CMD_LOCK          0x04U
#define FIDO_HID_CMD_INIT          0x06U
#define FIDO_HID_CMD_WINK          0x08U
#define FIDO_HID_CMD_CBOR          0x10U
#define FIDO_HID_CMD_CANCEL        0x11U
#define FIDO_HID_CMD_KEEPALIVE     0x3BU
#define FIDO_HID_CMD_ERROR         0x3FU

/* CTAPHID keepalive status bytes */
#define FIDO_KEEPALIVE_PROCESSING  0x01U
#define FIDO_KEEPALIVE_UPNEEDED    0x02U

/* CTAPHID error codes */
#define FIDO_HID_ERR_INVALID_CMD   0x01U
#define FIDO_HID_ERR_INVALID_PAR   0x02U
#define FIDO_HID_ERR_INVALID_LEN   0x03U
#define FIDO_HID_ERR_INVALID_SEQ   0x04U
#define FIDO_HID_ERR_MSG_TIMEOUT   0x05U
#define FIDO_HID_ERR_CHANNEL_BUSY  0x06U
#define FIDO_HID_ERR_INVALID_CID   0x0BU

/* CTAP2 commands */
#define CTAP2_CMD_MAKE_CREDENTIAL      0x01U
#define CTAP2_CMD_GET_ASSERTION        0x02U
#define CTAP2_CMD_GET_INFO             0x04U
#define CTAP2_CMD_CLIENT_PIN           0x06U
#define CTAP2_CMD_RESET                0x07U
#define CTAP2_CMD_GET_NEXT_ASSERTION   0x08U
#define CTAP2_CMD_CRED_MGMT            0x0AU
#define CTAP2_CMD_SELECTION            0x0BU
#define CTAP2_CMD_CRED_MGMT_PREVIEW    0x41U

/* CTAP2 status codes */
#define CTAP2_OK                       0x00U
#define CTAP1_ERR_INVALID_COMMAND      0x01U
#define CTAP1_ERR_INVALID_PARAMETER    0x02U
#define CTAP1_ERR_INVALID_LENGTH       0x03U
#define CTAP2_ERR_CBOR_UNEXPECTED_TYPE 0x11U
#define CTAP2_ERR_INVALID_CBOR         0x12U
#define CTAP2_ERR_MISSING_PARAMETER    0x14U
#define CTAP2_ERR_CREDENTIAL_EXCLUDED  0x19U
#define CTAP2_ERR_KEY_STORE_FULL       0x22U
#define CTAP2_ERR_UNSUPPORTED_ALG      0x27U
#define CTAP2_ERR_UNSUPPORTED_OPTION   0x2BU
#define CTAP2_ERR_OPERATION_DENIED     0x2DU
#define CTAP2_ERR_NO_CREDENTIALS       0x2EU
#define CTAP2_ERR_USER_ACTION_TIMEOUT  0x2FU
#define CTAP2_ERR_PIN_INVALID          0x31U
#define CTAP2_ERR_PIN_BLOCKED          0x32U
#define CTAP2_ERR_PIN_AUTH_INVALID     0x33U
#define CTAP2_ERR_PIN_AUTH_BLOCKED     0x34U
#define CTAP2_ERR_PIN_NOT_SET          0x35U
#define CTAP2_ERR_PIN_REQUIRED         0x36U
#define CTAP2_ERR_PIN_POLICY_VIOLATION 0x37U
#define CTAP2_ERR_KEEPALIVE_CANCEL     0x3AU

typedef enum {
    FIDO_CONFIRM_MAKE_CRED    = 0,
    FIDO_CONFIRM_GET_ASSERT   = 1,
    FIDO_CONFIRM_RESET        = 2,
    FIDO_CONFIRM_SELECTION    = 3,
    FIDO_CONFIRM_U2F_REGISTER = 4,
    FIDO_CONFIRM_U2F_AUTH     = 5,
} fido_confirm_op_t;

typedef enum {
    FIDO_CONFIRM_ACCEPT  = 0,
    FIDO_CONFIRM_DENY    = 1,
    FIDO_CONFIRM_TIMEOUT = 2,
} fido_confirm_res_t;

typedef struct fido_ctap_s fido_ctap_t;

typedef struct {
    fido_confirm_op_t op;
    const char       *rp_id;
    const char       *user_name;
    const char       *user_display;
    bool              resident_key;
    bool              uv_verified;
    fido_ctap_t      *ctap; /* Allows UI wait loop to emit KEEPALIVE(UPNEEDED) every 100ms */
} fido_confirm_req_t;

typedef struct {
    int                (*tx_packet)(const uint8_t pkt[FIDO_HID_PACKET_LEN], void *user);
    fido_confirm_res_t (*request_user_confirm)(const fido_confirm_req_t *req, void *user);
    void               (*on_wink)(void *user);
    uint64_t           (*now_ms)(void *user);
    void              *user;
} fido_ctap_callbacks_t;

typedef struct {
    uint8_t  cid[FIDO_CRED_ID_LEN];
    uint8_t  nonce[32];
    bool     has_user;
    uint8_t  user_id[64];
    uint8_t  user_id_len;
    uint8_t  cred_protect;
    char     user_name[64];
    char     user_display[64];
} fido_ga_candidate_t;

typedef struct {
    char    rp_id[64];
    uint8_t rp_id_hash[32];
} fido_cm_rp_t;

struct fido_ctap_s {
    fido_vault_t         *vault;
    char                  vault_path[128];
    uint8_t               uid16[16];
    uint32_t              kdf_iters;
    fido_ctap_callbacks_t cb;

    /* CTAPHID channel & reassembly state */
    uint32_t              next_cid;
    bool                  rx_active;
    uint32_t              rx_cid;
    uint8_t               rx_cmd;
    uint16_t              rx_total;
    uint16_t              rx_got;
    uint8_t               rx_next_seq;
    uint64_t              rx_start_ms;
    uint8_t               rx_buf[FIDO_CTAP_MAX_MSG];
    uint8_t               tx_buf[FIDO_CTAP_MAX_MSG];
    uint32_t              active_cid;

    /* CTAP2 ClientPIN Protocol 1 session state */
    bool                  ecdh_ready;
    uint8_t               ecdh_priv[32];
    uint8_t               ecdh_pub_x[32];
    uint8_t               ecdh_pub_y[32];
    bool                  pin_token_valid;
    uint8_t               pin_token[32];

    /* GetNextAssertion & hmac-secret cache */
    uint8_t               ga_rp_hash[32];
    uint8_t               ga_cdh[32];
    bool                  ga_uv;
    bool                  ga_has_hmac;
    uint8_t               ga_hmac_shared[32];
    uint8_t               ga_hmac_salts[64];
    size_t                ga_hmac_salt_len;
    int                   ga_total;
    int                   ga_next_idx;
    fido_ga_candidate_t   ga_cands[FIDO_VAULT_MAX_RK];

    /* CTAP2.1 CredentialManagement enumeration state */
    int                   cm_rp_total;
    int                   cm_rp_next;
    fido_cm_rp_t          cm_rps[FIDO_VAULT_MAX_RK];
    int                   cm_cred_total;
    int                   cm_cred_next;
    fido_rk_entry_t       cm_creds[FIDO_VAULT_MAX_RK];
};

void fido_ctap_init(fido_ctap_t *ctx, fido_vault_t *vault,
                    const char *vault_path, const uint8_t uid16[16],
                    uint32_t kdf_iters,
                    const fido_ctap_callbacks_t *cb);
void fido_ctap_deinit(fido_ctap_t *ctx);

/* Feed one 64-byte CTAPHID OUT packet into the state machine */
void fido_ctap_on_hid_packet(fido_ctap_t *ctx, const uint8_t pkt[FIDO_HID_PACKET_LEN]);

/* Send one CTAPHID_KEEPALIVE packet on the currently active channel */
void fido_ctap_send_keepalive(fido_ctap_t *ctx, uint8_t status);

/* Fixed 16-byte ArkEPass FIDO2 AAGUID */
extern const uint8_t FIDO_ARKEPASS_AAGUID[16];

#ifdef __cplusplus
}
#endif
