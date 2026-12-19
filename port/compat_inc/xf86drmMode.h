#pragma once

#include <stdint.h>

typedef struct { uint32_t connector_id; } drmModeConnector;
typedef struct { int count_crtcs; } drmModeRes;
typedef struct { int count_planes; } drmModePlaneRes;
typedef struct { uint32_t request; uint32_t sequence; } drmVBlank;
