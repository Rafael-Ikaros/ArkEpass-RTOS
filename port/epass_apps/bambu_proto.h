#ifndef EPASS_BAMBU_PROTO_H
#define EPASS_BAMBU_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BAMBU_MQTT_PORT         8883U
#define BAMBU_CAM_PORT          6000U
#define BAMBU_RTSPS_PORT        322U
#define BAMBU_RTSP_DEFAULT_PATH "/streaming/live/1"
#define BAMBU_CAM_AUTH_LEN      80U
#define BAMBU_CAM_HDR_LEN       16U
#define BAMBU_MAX_AMS_TRAYS     4
#define BAMBU_SDP_PARAM_CAP     512U

typedef enum {
    BAMBU_MODE_MOCK = 0,
    BAMBU_MODE_LAN,
    BAMBU_MODE_CLOUD,
} bambu_mode_t;

typedef enum {
    BAMBU_CAM_PROTO_AUTO = 0,
    BAMBU_CAM_PROTO_JPEG,
    BAMBU_CAM_PROTO_RTSPS,
} bambu_cam_proto_t;

typedef struct {
    bambu_mode_t mode;
    char printer_ip[64];
    char printer_serial[48];
    char access_code[32];
    char printer_name[48];
    char printer_model[16];
    bool camera;
    bambu_cam_proto_t camera_proto; /* auto / jpeg / rtsps */
    char camera_host[64];   /* Optional LAN bridge host (empty = use printer_ip) */
    uint16_t camera_port;   /* Optional camera port (0 = BAMBU_CAM_PORT 6000) */
    char rtsp_path[64];     /* RTSPS stream path (default /streaming/live/1) */
    int  rotation;          /* 0 = portrait dashboard, 90 = landscape camera+HUD */
    int  hud_corner;        /* 0=TR, 1=TL, 2=BR, 3=BL */
    char cloud_host[64];
    char cloud_account[64];
    char cloud_token[256];
    char cloud_serial[48];
} bambu_cfg_t;

typedef struct {
    bool     online;
    bool     is_cloud;
    bool     is_mock;
    char     gcode_state[24];
    char     subtask_name[96];
    int      progress;          /* 0..100 */
    int      remaining_min;     /* minutes */
    int      layer_num;
    int      total_layer_num;
    int      nozzle_temp_x10;   /* tenths of deg C (e.g. 2205 = 220.5 C) */
    int      nozzle_target_x10;
    int      bed_temp_x10;
    int      bed_target_x10;
    int      chamber_temp_x10;
    int      fan_cooling_pct;   /* 0..100 */
    int      fan_aux_pct;       /* 0..100 */
    int      fan_chamber_pct;   /* 0..100 */
    int      spd_lvl;           /* 1=静音 2=标准 3=运动 4=狂暴 */
    bool     chamber_light;
    char     wifi_signal[16];
    uint32_t print_error;

    int      ams_count;
    char     ams_type[BAMBU_MAX_AMS_TRAYS][12];
    uint32_t ams_color[BAMBU_MAX_AMS_TRAYS];
    int      ams_remain[BAMBU_MAX_AMS_TRAYS];
} bambu_state_t;

/* Config defaults & bambulab.txt parser (100% compatible with buildroot-epass-b01) */
void bambu_cfg_defaults(bambu_cfg_t *cfg);
void bambu_cfg_parse_text(bambu_cfg_t *cfg, const char *text);
const char *bambu_cfg_default_template(void);
bool bambu_cfg_has_lan(const bambu_cfg_t *cfg);
bool bambu_cfg_has_cloud(const bambu_cfg_t *cfg);
const char *bambu_cfg_effective_serial(const bambu_cfg_t *cfg, bool for_cloud);
const char *bambu_cfg_effective_cam_host(const bambu_cfg_t *cfg);
uint16_t    bambu_cfg_effective_cam_port(const bambu_cfg_t *cfg);
bool        bambu_cfg_prefers_rtsps(const bambu_cfg_t *cfg);
uint16_t    bambu_cfg_effective_rtsp_port(const bambu_cfg_t *cfg);
const char *bambu_cfg_effective_rtsp_path(const bambu_cfg_t *cfg);

/* State helpers */
void bambu_state_init(bambu_state_t *st);
const char *bambu_state_label_zh(const char *gcode_state);
const char *bambu_speed_label_zh(int spd_lvl);

/* Bambu JSON report delta parser & control command builders */
bool bambu_parse_report_json(const char *json, size_t len, bambu_state_t *st);
size_t bambu_build_pushall_json(char *out, size_t cap, uint32_t seq);
size_t bambu_build_print_cmd_json(char *out, size_t cap, uint32_t seq, const char *cmd);
size_t bambu_build_light_cmd_json(char *out, size_t cap, uint32_t seq, bool on);
size_t bambu_build_speed_cmd_json(char *out, size_t cap, uint32_t seq, int spd_lvl);

/* Minimal self-contained MQTT 3.1.1 packet encoder/decoder */
size_t bambu_mqtt_encode_varint(uint8_t out[4], uint32_t val);
int    bambu_mqtt_decode_varint(const uint8_t *buf, size_t len, uint32_t *val_out, size_t *hdr_bytes_out);
size_t bambu_mqtt_build_connect(uint8_t *out, size_t cap,
                                const char *client_id,
                                const char *username,
                                const char *password,
                                uint16_t keepalive_s);
size_t bambu_mqtt_build_subscribe(uint8_t *out, size_t cap, uint16_t packet_id, const char *topic);
size_t bambu_mqtt_build_publish(uint8_t *out, size_t cap, const char *topic,
                                const uint8_t *payload, size_t payload_len);
size_t bambu_mqtt_build_pingreq(uint8_t *out, size_t cap);
bool   bambu_mqtt_parse_publish(const uint8_t *body, size_t body_len, uint8_t flags,
                                char *topic_out, size_t topic_cap,
                                const uint8_t **payload_out, size_t *payload_len_out);

/* A1 / A1 mini / P1P / P1S TLS:6000 camera framing */
void bambu_cam_build_auth(uint8_t out[BAMBU_CAM_AUTH_LEN], const char *access_code);
bool bambu_cam_parse_hdr(const uint8_t hdr[BAMBU_CAM_HDR_LEN], uint32_t *out_len);

/* X1 / X2D / H2D RTSPS (:322) MD5, Digest Auth, SDP & RFC 6184 RTP H.264 Depacketizer */
void   bambu_md5_hex(const uint8_t *data, size_t len, char out_hex[33]);
size_t bambu_b64_encode(const uint8_t *src, size_t len, char *out, size_t cap);
size_t bambu_b64_decode(const char *src, size_t len, uint8_t *out, size_t cap);

typedef struct {
    char     user[32];
    char     pass[64];
    char     realm[96];
    char     nonce[128];
    char     opaque[96];
    bool     is_digest;
    bool     has_qop_auth;
    uint32_t nc;
} bambu_rtsp_auth_t;

void   bambu_rtsp_auth_init(bambu_rtsp_auth_t *auth, const char *user, const char *pass);
bool   bambu_rtsp_auth_parse_challenge(bambu_rtsp_auth_t *auth, const char *hdr_block);
size_t bambu_rtsp_auth_build_header(bambu_rtsp_auth_t *auth,
                                    const char *method, const char *uri,
                                    char *out, size_t cap);

typedef struct {
    char    track_url[256];
    int     video_pt;
    uint8_t sps_pps_annexb[BAMBU_SDP_PARAM_CAP];
    size_t  sps_pps_len;
    bool    has_video;
} bambu_sdp_info_t;

bool bambu_rtsp_parse_header_value(const char *hdr_block, const char *name,
                                   char *out, size_t cap);
bool bambu_rtsp_parse_session(const char *hdr_block, char *sid_out, size_t sid_cap,
                              uint32_t *timeout_s_out);
bool bambu_rtsp_parse_interleaved(const char *hdr_block, uint8_t *rtp_ch_out,
                                  uint8_t *rtcp_ch_out);
bool bambu_rtsp_parse_sdp(const char *sdp, const char *base_url, bambu_sdp_info_t *out);

typedef void (*bambu_rtp_au_cb_t)(const uint8_t *annexb, size_t len,
                                  uint32_t rtp_ts, bool has_idr, void *user);

typedef struct {
    uint8_t  *au_buf;
    size_t    au_cap;
    size_t    au_len;
    bool      au_has_idr;
    bool      au_has_vcl;
    bool      au_corrupt;

    bool      fu_active;
    size_t    fu_start_off;
    uint8_t   fu_nal_type;

    bool      have_ts;
    uint32_t  last_ts;
    bool      have_seq;
    uint16_t  last_seq;
    int       expected_pt;

    uint32_t  rtp_packets;
    uint32_t  seq_gaps;
    uint32_t  au_emitted;
    uint32_t  au_dropped;
} bambu_rtp_h264_t;

void bambu_rtp_h264_init(bambu_rtp_h264_t *d, uint8_t *au_buf, size_t au_cap, int expected_pt);
void bambu_rtp_h264_reset(bambu_rtp_h264_t *d);
void bambu_rtp_h264_push(bambu_rtp_h264_t *d, const uint8_t *pkt, size_t len,
                         bambu_rtp_au_cb_t on_au, void *user);

#ifdef __cplusplus
}
#endif

#endif /* EPASS_BAMBU_PROTO_H */
