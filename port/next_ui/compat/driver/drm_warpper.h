#pragma once

#include_next "driver/drm_warpper.h"

int drm_warpper_flush_layer(drm_warpper_t *w, int layer_id);
int drm_warpper_get_layer_pose(drm_warpper_t *w, int layer_id, int *x, int *y, int *alpha);
int drm_warpper_set_layer_pose(drm_warpper_t *w, int layer_id, int x, int y, int alpha, bool wait);
