#pragma once

#include "FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void *TimerHandle_t;
typedef void (*TimerCallbackFunction_t)(TimerHandle_t xTimer);

static inline TimerHandle_t xTimerCreate(const char *pcTimerName, TickType_t xTimerPeriodInTicks,
                                         UBaseType_t uxAutoReload, void *pvTimerID,
                                         TimerCallbackFunction_t pxCallbackFunction)
{
    (void)pcTimerName; (void)xTimerPeriodInTicks; (void)uxAutoReload;
    (void)pvTimerID; (void)pxCallbackFunction;
    return NULL;
}

static inline BaseType_t xTimerStart(TimerHandle_t t, TickType_t w) { (void)t; (void)w; return pdPASS; }
static inline BaseType_t xTimerStop(TimerHandle_t t, TickType_t w)  { (void)t; (void)w; return pdPASS; }
static inline BaseType_t xTimerDelete(TimerHandle_t t, TickType_t w){ (void)t; (void)w; return pdPASS; }

#ifdef __cplusplus
}
#endif
