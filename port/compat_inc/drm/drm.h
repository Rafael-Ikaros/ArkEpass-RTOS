#pragma once

#include <linux/types.h>

#define DRM_COMMAND_BASE 0x40U
#define DRM_IO(nr)        (nr)
#define DRM_IOW(nr, type) (nr)

#define fourcc_mod_code(vendor, val) (((__u64)(vendor) << 56) | (__u64)(val))
