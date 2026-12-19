#include "utils/timer.h"
#include "bsp_timer.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

typedef struct {
    bool     in_use;
    uint64_t next_fire_us;
} rtos_tm_meta_t;

static prts_timer_t *s_tm = NULL;
static rtos_tm_meta_t s_meta[PRTS_TIMER_MAX + 1];
static TaskHandle_t s_tm_task = NULL;
static SemaphoreHandle_t s_tm_wake = NULL;
static StaticSemaphore_t s_tm_wake_buf;
static volatile bool s_tm_stop = false;

static inline uint32_t tm_handle_id(prts_timer_handle_t h)
{
    return (uint32_t)(h & 0xFFFFFFFFULL);
}

static inline uint32_t tm_handle_gen(prts_timer_handle_t h)
{
    return (uint32_t)((h >> 32) & 0xFFFFFFFFULL);
}

static void tm_reclaim_slot_locked(prts_timer_t *tm, uint16_t id,
                                   prts_timer_userdata_dtor *dtor_out,
                                   void **ud_out)
{
    prts_timer_slot_t *s = &tm->slots[id];
    if (!s->reclaim_pending || s->callbacks_inflight != 0U) {
        return;
    }
    *dtor_out = s->userdata_dtor;
    *ud_out = s->userdata;
    s->cb = NULL;
    s->userdata = NULL;
    s->userdata_dtor = NULL;
    s->interval_us = 0;
    s->remaining = 0;
    s->reclaim_pending = false;
    s_meta[id].in_use = false;
    s_meta[id].next_fire_us = 0;
    if (tm->free_top < PRTS_TIMER_MAX) {
        tm->free_ids[tm->free_top++] = id;
    }
}

static void tm_dispatch_task(void *arg)
{
    prts_timer_t *tm = (prts_timer_t *)arg;

    while (!s_tm_stop) {
        uint64_t now_us = bsp_timer_get_us64();
        uint64_t earliest_us = UINT64_MAX;
        prts_timer_cb fire_cb = NULL;
        void *fire_ud = NULL;
        bool fire_last = false;
        uint16_t fire_id = 0;
        uint32_t fire_gen = 0;

        pthread_mutex_lock(&tm->mtx);
        for (uint16_t id = 1; id <= PRTS_TIMER_MAX; id++) {
            prts_timer_slot_t *s = &tm->slots[id];
            if (!s->active || !s_meta[id].in_use) {
                continue;
            }
            if (s_meta[id].next_fire_us <= now_us) {
                fire_cb = s->cb;
                fire_ud = s->userdata;
                fire_id = id;
                fire_gen = s->gen;

                if (s->remaining > 0) {
                    s->remaining--;
                    fire_last = (s->remaining == 0);
                } else {
                    fire_last = false;
                }

                if (fire_last || s->interval_us == 0ULL) {
                    fire_last = (s->remaining == 0);
                    s->active = false;
                    s->reclaim_pending = true;
                    s_meta[id].in_use = false;
                } else {
                    s_meta[id].next_fire_us = now_us + s->interval_us;
                }
                s->callbacks_inflight++;
                tm->callbacks_inflight++;
                break;
            }
            if (s_meta[id].next_fire_us < earliest_us) {
                earliest_us = s_meta[id].next_fire_us;
            }
        }
        pthread_mutex_unlock(&tm->mtx);

        if (fire_cb != NULL) {
            fire_cb(fire_ud, fire_last);

            prts_timer_userdata_dtor dtor = NULL;
            void *ud = NULL;
            pthread_mutex_lock(&tm->mtx);
            prts_timer_slot_t *s = &tm->slots[fire_id];
            if (s->callbacks_inflight > 0U) {
                s->callbacks_inflight--;
            }
            if (tm->callbacks_inflight > 0U) {
                tm->callbacks_inflight--;
            }
            if (s->gen == fire_gen && s->reclaim_pending && s->callbacks_inflight == 0U) {
                tm_reclaim_slot_locked(tm, fire_id, &dtor, &ud);
            }
            if (tm->callbacks_inflight == 0U) {
                pthread_cond_broadcast(&tm->idle_cv);
            }
            pthread_mutex_unlock(&tm->mtx);

            if (dtor != NULL && ud != NULL) {
                dtor(ud);
            }
            continue;
        }

        TickType_t wait_ticks = pdMS_TO_TICKS(50U);
        if (earliest_us != UINT64_MAX) {
            uint64_t diff_ms = (earliest_us > now_us) ? ((earliest_us - now_us) / 1000ULL) : 1ULL;
            if (diff_ms == 0ULL) diff_ms = 1ULL;
            if (diff_ms < 50ULL) wait_ticks = pdMS_TO_TICKS((uint32_t)diff_ms);
        }
        (void)xSemaphoreTake(s_tm_wake, wait_ticks);
    }

    vTaskDelete(NULL);
}

int prts_timer_init(prts_timer_t *tm)
{
    if (!tm) {
        return -EINVAL;
    }
    memset(tm, 0, sizeof(*tm));
    memset(s_meta, 0, sizeof(s_meta));
    pthread_mutex_init(&tm->mtx, NULL);
    tm->mtx_inited = true;
    pthread_cond_init(&tm->idle_cv, NULL);
    tm->idle_cv_inited = true;

    for (uint16_t i = 0; i < PRTS_TIMER_MAX; i++) {
        tm->free_ids[i] = (uint16_t)(PRTS_TIMER_MAX - i);
    }
    tm->free_top = PRTS_TIMER_MAX;
    tm->inited = true;
    s_tm = tm;
    s_tm_stop = false;

    if (s_tm_wake == NULL) {
        s_tm_wake = xSemaphoreCreateBinaryStatic(&s_tm_wake_buf);
    }
    if (s_tm_task == NULL) {
        xTaskCreate(tm_dispatch_task, "prts_tm", 8192, tm, 4, &s_tm_task);
    }
    return 0;
}

int prts_timer_destroy(prts_timer_t *tm)
{
    if (!tm || !tm->inited) {
        return 0;
    }
    s_tm_stop = true;
    if (s_tm_wake) {
        xSemaphoreGive(s_tm_wake);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    s_tm_task = NULL;

    pthread_mutex_lock(&tm->mtx);
    for (uint16_t id = 1; id <= PRTS_TIMER_MAX; id++) {
        prts_timer_slot_t *s = &tm->slots[id];
        if (s->active || s->reclaim_pending) {
            if (s->userdata_dtor && s->userdata) {
                s->userdata_dtor(s->userdata);
            }
            s->active = false;
            s->reclaim_pending = false;
            s->userdata = NULL;
            s->userdata_dtor = NULL;
        }
        s_meta[id].in_use = false;
    }
    tm->inited = false;
    pthread_mutex_unlock(&tm->mtx);

    pthread_cond_destroy(&tm->idle_cv);
    pthread_mutex_destroy(&tm->mtx);
    s_tm = NULL;
    return 0;
}

int prts_timer_create_ex(prts_timer_handle_t *out,
                         uint64_t start_delay_us,
                         uint64_t interval_us,
                         int64_t fire_count,
                         prts_timer_cb cb,
                         void *userdata,
                         prts_timer_userdata_dtor userdata_dtor)
{
    if (!out || !cb || !s_tm || !s_tm->inited) {
        return -EINVAL;
    }
    *out = 0;

    pthread_mutex_lock(&s_tm->mtx);
    if (s_tm->free_top == 0U) {
        pthread_mutex_unlock(&s_tm->mtx);
        return -ENOMEM;
    }
    uint16_t id = s_tm->free_ids[--s_tm->free_top];
    prts_timer_slot_t *s = &s_tm->slots[id];
    uint32_t gen = s->gen + 1U;
    if (gen == 0U) gen = 1U;

    memset(s, 0, sizeof(*s));
    s->gen = gen;
    s->active = true;
    s->cb = cb;
    s->userdata = userdata;
    s->userdata_dtor = userdata_dtor;
    s->interval_us = interval_us;
    s->remaining = fire_count;

    uint64_t delay = start_delay_us ? start_delay_us : (interval_us ? interval_us : 1000ULL);
    s_meta[id].in_use = true;
    s_meta[id].next_fire_us = bsp_timer_get_us64() + delay;

    *out = (((uint64_t)gen) << 32) | id;
    pthread_mutex_unlock(&s_tm->mtx);

    if (s_tm_wake) {
        xSemaphoreGive(s_tm_wake);
    }
    return 0;
}

int prts_timer_create(prts_timer_handle_t *out,
                      uint64_t start_delay_us,
                      uint64_t interval_us,
                      int64_t fire_count,
                      prts_timer_cb cb,
                      void *userdata)
{
    return prts_timer_create_ex(out, start_delay_us, interval_us, fire_count, cb, userdata, NULL);
}

static int tm_cancel_common(prts_timer_handle_t handle, bool sync)
{
    if (!handle || !s_tm || !s_tm->inited) {
        return 0;
    }
    uint32_t id = tm_handle_id(handle);
    uint32_t gen = tm_handle_gen(handle);
    if (id == 0U || id > PRTS_TIMER_MAX) {
        return 0;
    }

    prts_timer_userdata_dtor dtor = NULL;
    void *ud = NULL;

    pthread_mutex_lock(&s_tm->mtx);
    prts_timer_slot_t *s = &s_tm->slots[id];
    if (s->gen == gen && (s->active || s->reclaim_pending)) {
        s->active = false;
        s->reclaim_pending = true;
        s_meta[id].in_use = false;
        if (sync) {
            while (s->callbacks_inflight > 0U && s->gen == gen) {
                pthread_cond_wait(&s_tm->idle_cv, &s_tm->mtx);
            }
        }
        if (s->gen == gen && s->callbacks_inflight == 0U) {
            tm_reclaim_slot_locked(s_tm, (uint16_t)id, &dtor, &ud);
        }
    }
    pthread_mutex_unlock(&s_tm->mtx);

    if (dtor != NULL && ud != NULL) {
        dtor(ud);
    }
    return 0;
}

int prts_timer_cancel(prts_timer_handle_t handle)
{
    return tm_cancel_common(handle, false);
}

int prts_timer_cancel_sync(prts_timer_handle_t handle)
{
    return tm_cancel_common(handle, true);
}
