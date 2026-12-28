#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int32_t  BaseType_t;
typedef uint32_t UBaseType_t;
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;

#define pdFALSE                 ((BaseType_t)0)
#define pdTRUE                  ((BaseType_t)1)
#define pdPASS                  (pdTRUE)
#define pdFAIL                  (pdFALSE)
#define errQUEUE_EMPTY          ((BaseType_t)0)
#define errQUEUE_FULL           ((BaseType_t)0)

#define configTICK_RATE_HZ      1000U
#define portTICK_PERIOD_MS      1U
#define portMAX_DELAY           ((TickType_t)0xFFFFFFFFUL)
#define configMINIMAL_STACK_SIZE 1024U
#define configMAX_PRIORITIES    16U

#define pdMS_TO_TICKS(ms)       ((TickType_t)(ms))
#define portYIELD_FROM_ISR(x)   ((void)(x))

static inline void *pvPortMalloc(size_t sz) { return malloc(sz); }
static inline void  vPortFree(void *p)      { free(p); }
static inline size_t xPortGetFreeHeapSize(void)            { return 24U * 1024U * 1024U; }
static inline size_t xPortGetMinimumEverFreeHeapSize(void) { return 20U * 1024U * 1024U; }

#ifdef __cplusplus
}
#endif
