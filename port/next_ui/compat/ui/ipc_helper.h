#pragma once
#include <stdbool.h>

typedef enum {
    UI_IPC_HELPER_REQ_TYPE_SET_CURRENT_SCREEN = 0,
    UI_IPC_HELPER_REQ_TYPE_FORCE_DISPIMG = 1,
    UI_IPC_HELPER_REQ_TYPE_REFRESH_OPLIST = 2,
    UI_IPC_HELPER_REQ_TYPE_UIX_SHOW = 3,
    UI_IPC_HELPER_REQ_TYPE_UIX_DISMISS = 4,
    UI_IPC_HELPER_REQ_TYPE_RELOAD_APPS = 5,
    UI_IPC_HELPER_REQ_TYPE_REBUILD_OPLIST = 6,
} ui_ipc_helper_req_type_t;

typedef struct {
    ui_ipc_helper_req_type_t type;
    int target_screen;
    char dispimg_path[128];
    bool on_heap;
} ui_ipc_helper_req_t;

void ui_ipc_helper_init(void);
void ui_ipc_helper_destroy(void);
void ui_ipc_helper_request(ui_ipc_helper_req_t *req);
