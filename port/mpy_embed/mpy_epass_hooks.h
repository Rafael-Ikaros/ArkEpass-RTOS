#ifndef MPY_EPASS_HOOKS_H
#define MPY_EPASS_HOOKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      (*get_screen)(void);
    void     (*set_screen)(int scr_id);
    void     (*warning)(const char *title, const char *desc, const char *icon, uint32_t color);
    void     (*force_dispimg)(const char *path);
    void     (*prts_status)(int *state, int *count, int *index);
    int      (*set_operator)(int idx);
    int      (*get_operator_info)(int idx, char *name, size_t name_sz,
                                  char *desc, size_t desc_sz, int *source);
    void     (*set_auto_switch_blocked)(bool blocked);
    int      (*get_brightness)(void);
    void     (*set_brightness)(int level);
    void     (*get_video_path)(char *out, size_t out_sz);
    int      (*play_video)(const char *path);
    uint32_t (*uptime_ms)(void);
    void     (*sleep_ms)(uint32_t ms);
    int      (*battery_raw)(void);
    int      (*read_file)(const char *path, char *buf, size_t max_len);
    int      (*write_file)(const char *path, const char *data, size_t len);
} mpy_epass_hooks_t;

void mpy_epass_set_hooks(const mpy_epass_hooks_t *hooks);

#ifdef __cplusplus
}
#endif

#endif /* MPY_EPASS_HOOKS_H */
