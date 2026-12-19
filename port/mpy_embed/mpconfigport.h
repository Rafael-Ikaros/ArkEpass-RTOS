#include <port/mpconfigport_common.h>

/* Core feature level: Python 3 basics, f-strings, exceptions, collections, json, math, struct */
#define MICROPY_CONFIG_ROM_LEVEL                (MICROPY_CONFIG_ROM_LEVEL_CORE_FEATURES)

#define MICROPY_ENABLE_COMPILER                 (1)
#define MICROPY_ENABLE_GC                       (1)
#define MICROPY_PY_GC                           (1)
#define MICROPY_PERSISTENT_CODE_LOAD            (1)
#define MICROPY_FLOAT_IMPL                      (MICROPY_FLOAT_IMPL_DOUBLE)
#define MICROPY_LONGINT_IMPL                    (MICROPY_LONGINT_IMPL_MPZ)

#define MICROPY_PY_BUILTINS_SLICE_ATTRS         (1)
#define MICROPY_PY_COLLECTIONS                  (1)
#define MICROPY_PY_JSON                         (1)
#define MICROPY_PY_MATH                         (1)
#define MICROPY_PY_STRUCT                       (1)
#define MICROPY_PY_BINASCII                     (1)
#define MICROPY_PY_RE                           (0)
#define MICROPY_PY_SYS                          (1)
#define MICROPY_PY_SYS_EXIT                     (1)
#define MICROPY_PY_SYS_PLATFORM                 "epass-freertos"
#define MICROPY_HW_BOARD_NAME                   "ArkEPass F1C200s"
#define MICROPY_HW_MCU_NAME                     "suniv-arm926"

/* Avoid pulling in platform/extmod files we don't include in embed package */
#define MICROPY_PY_PLATFORM                     (0)
#define MICROPY_PY_OS                           (0)
#define MICROPY_PY_TIME                         (0)
#define MICROPY_PY_IO                           (1)
#define MICROPY_PY_IO_IOBASE                    (0)
#define MICROPY_PY_IO_BYTESIO                   (1)
#define MICROPY_PY_ERRNO                        (0)
#define MICROPY_PY_SELECT                       (0)
#define MICROPY_PY_ASYNCIO                      (0)
#define MICROPY_PY_DEFLATE                      (0)
#define MICROPY_PY_HASHLIB                      (0)
#define MICROPY_PY_RANDOM                       (0)
#define MICROPY_PY_CRYPTOLIB                    (0)
#define MICROPY_PY_FRAMEBUF                     (0)

/* Enable custom epass built-in C module */
#define MICROPY_PY_EPASS                        (1)
