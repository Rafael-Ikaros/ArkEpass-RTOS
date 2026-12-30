#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"
#include "bsp_timer.h"

/* ---------- Mutex ---------- */

typedef struct {
    SemaphoreHandle_t sem;
    bool recursive;
} rtos_mtx_t;

static rtos_mtx_t *mtx_ensure(pthread_mutex_t *m)
{
    if (!m) {
        return NULL;
    }
    taskENTER_CRITICAL();
    if (*m == PTHREAD_MUTEX_INITIALIZER || *m == 0U) {
        rtos_mtx_t *obj = (rtos_mtx_t *)calloc(1, sizeof(*obj));
        if (obj) {
            obj->sem = xSemaphoreCreateMutex();
            obj->recursive = false;
            if (!obj->sem) {
                free(obj);
                obj = NULL;
            }
        }
        *m = (pthread_mutex_t)(uintptr_t)obj;
    }
    rtos_mtx_t *ret = (rtos_mtx_t *)(uintptr_t)(*m);
    taskEXIT_CRITICAL();
    return ret;
}

int pthread_mutex_init(pthread_mutex_t *mutex, const pthread_mutexattr_t *attr)
{
    if (!mutex) {
        return EINVAL;
    }
    rtos_mtx_t *obj = (rtos_mtx_t *)calloc(1, sizeof(*obj));
    if (!obj) {
        return ENOMEM;
    }
    obj->recursive = (attr && attr->recursive);
    obj->sem = obj->recursive ? xSemaphoreCreateRecursiveMutex() : xSemaphoreCreateMutex();
    if (!obj->sem) {
        free(obj);
        return ENOMEM;
    }
    *mutex = (pthread_mutex_t)(uintptr_t)obj;
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    if (!mutex) {
        return EINVAL;
    }
    if (*mutex == PTHREAD_MUTEX_INITIALIZER || *mutex == 0U) {
        return 0;
    }
    rtos_mtx_t *obj = (rtos_mtx_t *)(uintptr_t)(*mutex);
    if (obj->sem) {
        vSemaphoreDelete(obj->sem);
    }
    free(obj);
    *mutex = 0U;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    rtos_mtx_t *obj = mtx_ensure(mutex);
    if (!obj || !obj->sem) {
        return EINVAL;
    }
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return 0;
    }
    if (obj->recursive) {
        xSemaphoreTakeRecursive(obj->sem, portMAX_DELAY);
    } else {
        xSemaphoreTake(obj->sem, portMAX_DELAY);
    }
    return 0;
}

int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    rtos_mtx_t *obj = mtx_ensure(mutex);
    if (!obj || !obj->sem) {
        return EINVAL;
    }
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return 0;
    }
    BaseType_t ok = obj->recursive ? xSemaphoreTakeRecursive(obj->sem, 0)
                                   : xSemaphoreTake(obj->sem, 0);
    return (ok == pdTRUE) ? 0 : EBUSY;
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    if (!mutex || *mutex == 0U || *mutex == PTHREAD_MUTEX_INITIALIZER) {
        return EINVAL;
    }
    rtos_mtx_t *obj = (rtos_mtx_t *)(uintptr_t)(*mutex);
    if (xTaskGetSchedulerState() != taskSCHEDULER_RUNNING) {
        return 0;
    }
    if (obj->recursive) {
        xSemaphoreGiveRecursive(obj->sem);
    } else {
        xSemaphoreGive(obj->sem);
    }
    return 0;
}

/* ---------- Condvar ---------- */

/* Dedicated FreeRTOS Direct Task Notification slot (index 0 is used by LVGL).
 * Avoids stack-allocated StaticSemaphore_t UAF when cond_timedwait races with signal/broadcast. */
#define PTHREAD_COND_NOTIFY_INDEX 2U

typedef struct cond_waiter {
    TaskHandle_t task;
    bool signaled;
    struct cond_waiter *next;
} cond_waiter_t;

typedef struct {
    cond_waiter_t *head;
    cond_waiter_t *tail;
} rtos_cond_t;

static rtos_cond_t *cond_ensure(pthread_cond_t *c)
{
    if (!c) {
        return NULL;
    }
    taskENTER_CRITICAL();
    if (*c == PTHREAD_COND_INITIALIZER || *c == 0U) {
        rtos_cond_t *obj = (rtos_cond_t *)calloc(1, sizeof(*obj));
        *c = (pthread_cond_t)(uintptr_t)obj;
    }
    rtos_cond_t *ret = (rtos_cond_t *)(uintptr_t)(*c);
    taskEXIT_CRITICAL();
    return ret;
}

int pthread_condattr_init(pthread_condattr_t *attr)
{
    if (attr) {
        memset(attr, 0, sizeof(*attr));
    }
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *attr, clockid_t clock_id)
{
    (void)attr;
    (void)clock_id;
    return 0;
}

int pthread_cond_init(pthread_cond_t *cond, const pthread_condattr_t *attr)
{
    (void)attr;
    if (!cond) {
        return EINVAL;
    }
    rtos_cond_t *obj = (rtos_cond_t *)calloc(1, sizeof(*obj));
    if (!obj) {
        return ENOMEM;
    }
    *cond = (pthread_cond_t)(uintptr_t)obj;
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *cond)
{
    if (!cond) {
        return EINVAL;
    }
    if (*cond == PTHREAD_COND_INITIALIZER || *cond == 0U) {
        return 0;
    }
    free((void *)(uintptr_t)(*cond));
    *cond = 0U;
    return 0;
}

static int cond_wait_ticks(pthread_cond_t *cond, pthread_mutex_t *mutex, TickType_t ticks)
{
    rtos_cond_t *cv = cond_ensure(cond);
    if (!cv || !mutex) {
        return EINVAL;
    }

    /* Clear any stale notification before queueing on cv */
    (void)ulTaskNotifyTakeIndexed(PTHREAD_COND_NOTIFY_INDEX, pdTRUE, 0);

    cond_waiter_t w;
    w.task = xTaskGetCurrentTaskHandle();
    w.signaled = false;
    w.next = NULL;

    taskENTER_CRITICAL();
    if (cv->tail) {
        cv->tail->next = &w;
        cv->tail = &w;
    } else {
        cv->head = &w;
        cv->tail = &w;
    }
    taskEXIT_CRITICAL();

    pthread_mutex_unlock(mutex);
    uint32_t got = ulTaskNotifyTakeIndexed(PTHREAD_COND_NOTIFY_INDEX, pdTRUE, ticks);

    bool was_signaled = false;
    taskENTER_CRITICAL();
    was_signaled = w.signaled;
    if (!was_signaled) {
        cond_waiter_t *prev = NULL, *cur = cv->head;
        while (cur) {
            if (cur == &w) {
                if (prev) prev->next = cur->next;
                else      cv->head = cur->next;
                if (cv->tail == cur) cv->tail = prev;
                break;
            }
            prev = cur;
            cur = cur->next;
        }
    }
    taskEXIT_CRITICAL();

    /* If a signaller popped &w right as timeout expired, rendezvous with its
     * xTaskNotifyGiveIndexed() before returning so this task's TCB stays valid
     * and the wakeup is cleanly consumed without ever touching stack memory. */
    if (was_signaled && got == 0U) {
        (void)ulTaskNotifyTakeIndexed(PTHREAD_COND_NOTIFY_INDEX, pdTRUE, portMAX_DELAY);
        got = 1U;
    }

    pthread_mutex_lock(mutex);
    return (was_signaled || got > 0U) ? 0 : ETIMEDOUT;
}

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    return cond_wait_ticks(cond, mutex, portMAX_DELAY);
}

int pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                           const struct timespec *abstime)
{
    if (!abstime) {
        return EINVAL;
    }
    uint64_t now_us = bsp_timer_get_us64();
    uint64_t target_us = (uint64_t)abstime->tv_sec * 1000000ULL +
                         (uint64_t)(abstime->tv_nsec / 1000L);
    if (target_us <= now_us) {
        pthread_mutex_unlock(mutex);
        pthread_mutex_lock(mutex);
        return ETIMEDOUT;
    }
    uint64_t diff_ms = (target_us - now_us + 999ULL) / 1000ULL;
    if (diff_ms > 0x7FFFFFFFULL) {
        return cond_wait_ticks(cond, mutex, portMAX_DELAY);
    }
    return cond_wait_ticks(cond, mutex, pdMS_TO_TICKS((uint32_t)diff_ms));
}

int pthread_cond_signal(pthread_cond_t *cond)
{
    rtos_cond_t *cv = cond_ensure(cond);
    if (!cv) {
        return EINVAL;
    }
    TaskHandle_t wake = NULL;
    taskENTER_CRITICAL();
    if (cv->head) {
        cond_waiter_t *w = cv->head;
        cv->head = w->next;
        if (!cv->head) {
            cv->tail = NULL;
        }
        w->next = NULL;
        w->signaled = true;
        wake = w->task;
    }
    taskEXIT_CRITICAL();
    if (wake) {
        xTaskNotifyGiveIndexed(wake, PTHREAD_COND_NOTIFY_INDEX);
    }
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *cond)
{
    rtos_cond_t *cv = cond_ensure(cond);
    if (!cv) {
        return EINVAL;
    }
    for (;;) {
        TaskHandle_t wake = NULL;
        taskENTER_CRITICAL();
        if (cv->head) {
            cond_waiter_t *w = cv->head;
            cv->head = w->next;
            if (!cv->head) {
                cv->tail = NULL;
            }
            w->next = NULL;
            w->signaled = true;
            wake = w->task;
        }
        taskEXIT_CRITICAL();
        if (!wake) {
            break;
        }
        xTaskNotifyGiveIndexed(wake, PTHREAD_COND_NOTIFY_INDEX);
    }
    return 0;
}

/* ---------- RWLock (clean mutex wrapper on single-core MCU) ---------- */

int pthread_rwlock_init(pthread_rwlock_t *rwlock, const pthread_rwlockattr_t *attr)
{
    (void)attr;
    return pthread_mutex_init((pthread_mutex_t *)rwlock, NULL);
}

int pthread_rwlock_destroy(pthread_rwlock_t *rwlock)
{
    return pthread_mutex_destroy((pthread_mutex_t *)rwlock);
}

int pthread_rwlock_rdlock(pthread_rwlock_t *rwlock)
{
    return pthread_mutex_lock((pthread_mutex_t *)rwlock);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *rwlock)
{
    return pthread_mutex_lock((pthread_mutex_t *)rwlock);
}

int pthread_rwlock_unlock(pthread_rwlock_t *rwlock)
{
    return pthread_mutex_unlock((pthread_mutex_t *)rwlock);
}

/* ---------- Threads ---------- */

typedef struct {
    void *(*fn)(void *);
    void *arg;
    void *retval;
    TaskHandle_t task_h;
    SemaphoreHandle_t done_sem;
    StaticSemaphore_t done_sem_buf;
    bool detached;
    bool exited;
} rtos_thread_t;

#define MAX_TRACKED_THREADS 24
static rtos_thread_t *s_tracked[MAX_TRACKED_THREADS];

static void track_register(rtos_thread_t *th)
{
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_TRACKED_THREADS; i++) {
        if (!s_tracked[i]) { s_tracked[i] = th; break; }
    }
    taskEXIT_CRITICAL();
}

static void track_unregister(rtos_thread_t *th)
{
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_TRACKED_THREADS; i++) {
        if (s_tracked[i] == th) { s_tracked[i] = NULL; break; }
    }
    taskEXIT_CRITICAL();
}

static void rtos_thread_trampoline(void *param)
{
    rtos_thread_t *th = (rtos_thread_t *)param;
    void *rv = th->fn(th->arg);
    th->retval = rv;
    if (th->detached) {
        track_unregister(th);
        free(th);
    } else {
        th->exited = true;
        xSemaphoreGive(th->done_sem);
    }
    vTaskDelete(NULL);
}

int pthread_attr_init(pthread_attr_t *attr)
{
    if (!attr) return EINVAL;
    memset(attr, 0, sizeof(*attr));
    attr->is_initialized = 1;
    attr->stacksize = 16384;
    attr->detachstate = PTHREAD_CREATE_JOINABLE;
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *attr)
{
    if (!attr) return EINVAL;
    attr->is_initialized = 0;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *attr, size_t stacksize)
{
    if (!attr) return EINVAL;
    attr->stacksize = (int)stacksize;
    return 0;
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *arg)
{
    if (!thread || !start_routine) {
        return EINVAL;
    }
    rtos_thread_t *th = (rtos_thread_t *)calloc(1, sizeof(*th));
    if (!th) {
        return ENOMEM;
    }
    th->fn = start_routine;
    th->arg = arg;
    th->detached = (attr && attr->detachstate == PTHREAD_CREATE_DETACHED);
    th->done_sem = xSemaphoreCreateBinaryStatic(&th->done_sem_buf);

    /* 64 KiB default pthread stack: prts_tick_thread & overlay_worker_thread invoke
     * FreeType CFF/Smooth/Autohint rasterization (~16-25 KiB single frame on ARM926). */
    uint32_t stack_bytes = (attr && attr->stacksize > 0) ? (uint32_t)attr->stacksize : 65536U;
    if (stack_bytes < 16384U) {
        stack_bytes = 16384U;
    }
    configSTACK_DEPTH_TYPE stack_words = (configSTACK_DEPTH_TYPE)(stack_bytes / sizeof(StackType_t));

    TaskHandle_t task_h = NULL;
    th->task_h = NULL;
    track_register(th);
    BaseType_t rc = xTaskCreate(rtos_thread_trampoline, "pth", stack_words, th, 4, &task_h);
    if (rc != pdPASS) {
        track_unregister(th);
        free(th);
        return EAGAIN;
    }
    th->task_h = task_h;
    *thread = (pthread_t)(uintptr_t)th;
    return 0;
}

int pthread_join(pthread_t thread, void **retval)
{
    rtos_thread_t *th = (rtos_thread_t *)(uintptr_t)thread;
    if (!th || th->detached) {
        return EINVAL;
    }
    xSemaphoreTake(th->done_sem, portMAX_DELAY);
    if (retval) {
        *retval = th->retval;
    }
    track_unregister(th);
    free(th);
    return 0;
}

int pthread_detach(pthread_t thread)
{
    rtos_thread_t *th = (rtos_thread_t *)(uintptr_t)thread;
    if (!th) {
        return EINVAL;
    }
    if (th->exited) {
        track_unregister(th);
        free(th);
    } else {
        th->detached = true;
    }
    return 0;
}

pthread_t pthread_self(void)
{
    TaskHandle_t cur = xTaskGetCurrentTaskHandle();
    taskENTER_CRITICAL();
    for (int i = 0; i < MAX_TRACKED_THREADS; i++) {
        if (s_tracked[i] && s_tracked[i]->task_h == cur) {
            pthread_t pt = (pthread_t)(uintptr_t)s_tracked[i];
            taskEXIT_CRITICAL();
            return pt;
        }
    }
    taskEXIT_CRITICAL();
    return (pthread_t)(uintptr_t)cur;
}

int pthread_equal(pthread_t t1, pthread_t t2)
{
    return (t1 == t2) ? 1 : 0;
}
