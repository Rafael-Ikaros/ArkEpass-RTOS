#pragma once
#include <stdbool.h>
#include "overlay/opinfo.h"

typedef struct {
    bool active, interactive, pending;
    char animation[128];
    float time, duration;
    unsigned long long transitions, interactions;
} overlay_spine_status_t;

static inline void overlay_spine_show(overlay_t *overlay, const olopinfo_params_t *params)
{
    (void)overlay;
    (void)params;
}

static inline bool overlay_spine_restore_locked(overlay_t *overlay)
{
    (void)overlay;
    return true;
}

static inline bool overlay_spine_interact(void)
{
    return false;
}

static inline void overlay_spine_status(overlay_spine_status_t *status)
{
    if (status) {
        status->active = false;
        status->interactive = false;
        status->pending = false;
        status->animation[0] = '\0';
        status->time = 0.0f;
        status->duration = 0.0f;
        status->transitions = 0ULL;
        status->interactions = 0ULL;
    }
}
