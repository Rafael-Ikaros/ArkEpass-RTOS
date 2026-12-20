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
#define BAMBU_CAM_AUTH_LEN      80U
#define BAMBU_CAM_HDR_LEN       16U
#define BAMBU_MAX_AMS_TRAYS     4

typedef enum {
    BAMBU_MODE_MOCK = 0,
    BAMBU_MODE_LAN,
    BAMBU_MODE_CLOUD,
} bambu_mode_t;

typedef struct {
    bambu_mode_t mode;
    char printer_ip[64];
    char printer_serial[48];
    char access_code[32];
    char printer_name[48];
    char printer_model[16];
    bool camera;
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

#ifdef __cplusplus
}
#endif

#endif /* EPASS_BAMBU_PROTO_H */
