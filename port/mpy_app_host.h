#ifndef MPY_APP_HOST_H
#define MPY_APP_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MPY_MAX_APPS 16

typedef struct {
    char name[48];
    char desc[160];
    char icon_path[128];
    char script_path[192];
    const char *builtin_src; /* non-NULL for built-in demo apps */
    bool from_sd;
    bool is_bg;
    bool running;
} mpy_app_entry_t;

void mpy_app_host_init(void);
void mpy_app_host_rescan(void);

int  mpy_app_host_count(void);
const mpy_app_entry_t *mpy_app_host_get(int idx);

/* Launch an app from SCREEN_APPLIST asynchronously in the mpy worker task */
int  mpy_app_host_launch(int idx);

/* Synchronous execution (used by CLI / Telnet / tests) with stdout capture */
int  mpy_app_host_eval(const char *code, char *out_buf, size_t out_sz);
int  mpy_app_host_run_file(const char *path, char *out_buf, size_t out_sz);

#ifdef __cplusplus
}
#endif

#endif /* MPY_APP_HOST_H */
