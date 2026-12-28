#define _GNU_SOURCE
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "queue.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t sim_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void abs_timeout_mono(struct timespec *out, TickType_t ticks_ms)
{
    clock_gettime(CLOCK_MONOTONIC, out);
    uint64_t ns = (uint64_t)out->tv_nsec + (uint64_t)ticks_ms * 1000000ULL;
    out->tv_sec += (time_t)(ns / 1000000000ULL);
    out->tv_nsec = (long)(ns % 1000000000ULL);
}

/* ---- Tasks ---- */

typedef struct {
    TaskFunction_t fn;
    void          *arg;
    pthread_t      tid;
} sim_task_wrap_t;

static void *sim_task_trampoline(void *p)
{
    sim_task_wrap_t *w = (sim_task_wrap_t *)p;
    TaskFunction_t fn = w->fn;
    void *arg = w->arg;
    free(w);
    fn(arg);
    return NULL;
}

BaseType_t xTaskCreate(TaskFunction_t pxTaskCode,
                       const char *pcName,
                       uint32_t usStackDepth,
                       void *pvParameters,
                       UBaseType_t uxPriority,
                       TaskHandle_t *pxCreatedTask)
{
    (void)pcName;
    (void)usStackDepth;
    (void)uxPriority;
    if (!pxTaskCode) return pdFAIL;

    sim_task_wrap_t *w = (sim_task_wrap_t *)calloc(1, sizeof(*w));
    if (!w) return pdFAIL;
    w->fn = pxTaskCode;
    w->arg = pvParameters;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 2U * 1024U * 1024U);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    pthread_t tid;
    int rc = pthread_create(&tid, &attr, sim_task_trampoline, w);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(w);
        return pdFAIL;
    }
    if (pxCreatedTask) {
        *pxCreatedTask = (TaskHandle_t)(uintptr_t)tid;
    }
    return pdPASS;
}

void vTaskDelay(TickType_t xTicksToDelay)
{
    if (xTicksToDelay == 0U) {
        sched_yield();
        return;
    }
    struct timespec ts;
    ts.tv_sec = (time_t)(xTicksToDelay / 1000U);
    ts.tv_nsec = (long)((xTicksToDelay % 1000U) * 1000000UL);
    nanosleep(&ts, NULL);
}

void vTaskDelayUntil(TickType_t *pxPreviousWakeTime, TickType_t xTimeIncrement)
{
    if (!pxPreviousWakeTime) {
        vTaskDelay(xTimeIncrement);
        return;
    }
    TickType_t target = *pxPreviousWakeTime + xTimeIncrement;
    TickType_t now = xTaskGetTickCount();
    int32_t diff = (int32_t)(target - now);
    if (diff > 0) {
        vTaskDelay((TickType_t)diff);
    }
    *pxPreviousWakeTime = target;
}

void vTaskDelete(TaskHandle_t xTaskToDelete)
{
    if (xTaskToDelete == NULL) {
        pthread_exit(NULL);
    }
}

TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)sim_mono_ms();
}

TickType_t xTaskGetTickCountFromISR(void)
{
    return xTaskGetTickCount();
}

BaseType_t xTaskGetSchedulerState(void)
{
    return taskSCHEDULER_RUNNING;
}

TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return (TaskHandle_t)(uintptr_t)pthread_self();
}

void taskYIELD(void)
{
    sched_yield();
}

/* ---- Semaphores & Mutexes ---- */

typedef enum {
    SIM_SEM_MUTEX = 0,
    SIM_SEM_REC_MUTEX,
    SIM_SEM_COUNTING,
} sim_sem_kind_t;

typedef struct {
    sim_sem_kind_t  kind;
    pthread_mutex_t mtx;
    pthread_cond_t  cv;
    uint32_t        count;
    uint32_t        max_count;
} sim_sem_t;

static sim_sem_t *sem_alloc(sim_sem_kind_t kind, uint32_t init_c, uint32_t max_c)
{
    sim_sem_t *s = (sim_sem_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->kind = kind;
    s->count = init_c;
    s->max_count = max_c;

    pthread_mutexattr_t mattr;
    pthread_mutexattr_init(&mattr);
    if (kind == SIM_SEM_REC_MUTEX) {
        pthread_mutexattr_settype(&mattr, PTHREAD_MUTEX_RECURSIVE);
    }
    pthread_mutex_init(&s->mtx, &mattr);
    pthread_mutexattr_destroy(&mattr);

    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&s->cv, &cattr);
    pthread_condattr_destroy(&cattr);
    return s;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return sem_alloc(SIM_SEM_MUTEX, 1U, 1U);
}

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    return sem_alloc(SIM_SEM_REC_MUTEX, 1U, 1U);
}

SemaphoreHandle_t xSemaphoreCreateBinary(void)
{
    return sem_alloc(SIM_SEM_COUNTING, 0U, 1U);
}

SemaphoreHandle_t xSemaphoreCreateCounting(UBaseType_t uxMaxCount, UBaseType_t uxInitialCount)
{
    return sem_alloc(SIM_SEM_COUNTING, uxInitialCount, uxMaxCount ? uxMaxCount : 1U);
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t xSemaphore, TickType_t xTicksToWait)
{
    sim_sem_t *s = (sim_sem_t *)xSemaphore;
    if (!s) return pdFALSE;

    if (s->kind == SIM_SEM_MUTEX || s->kind == SIM_SEM_REC_MUTEX) {
        if (xTicksToWait == portMAX_DELAY) {
            return (pthread_mutex_lock(&s->mtx) == 0) ? pdTRUE : pdFALSE;
        }
        if (xTicksToWait == 0U) {
            return (pthread_mutex_trylock(&s->mtx) == 0) ? pdTRUE : pdFALSE;
        }
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        uint64_t ns = (uint64_t)dl.tv_nsec + (uint64_t)xTicksToWait * 1000000ULL;
        dl.tv_sec += (time_t)(ns / 1000000000ULL);
        dl.tv_nsec = (long)(ns % 1000000000ULL);
        return (pthread_mutex_timedlock(&s->mtx, &dl) == 0) ? pdTRUE : pdFALSE;
    }

    pthread_mutex_lock(&s->mtx);
    if (xTicksToWait == 0U) {
        if (s->count > 0U) {
            s->count--;
            pthread_mutex_unlock(&s->mtx);
            return pdTRUE;
        }
        pthread_mutex_unlock(&s->mtx);
        return pdFALSE;
    }
    struct timespec dl;
    if (xTicksToWait != portMAX_DELAY) {
        abs_timeout_mono(&dl, xTicksToWait);
    }
    while (s->count == 0U) {
        int rc = (xTicksToWait == portMAX_DELAY)
            ? pthread_cond_wait(&s->cv, &s->mtx)
            : pthread_cond_timedwait(&s->cv, &s->mtx, &dl);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&s->mtx);
            return pdFALSE;
        }
    }
    s->count--;
    pthread_mutex_unlock(&s->mtx);
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t xSemaphore)
{
    sim_sem_t *s = (sim_sem_t *)xSemaphore;
    if (!s) return pdFALSE;
    if (s->kind == SIM_SEM_MUTEX || s->kind == SIM_SEM_REC_MUTEX) {
        return (pthread_mutex_unlock(&s->mtx) == 0) ? pdTRUE : pdFALSE;
    }
    pthread_mutex_lock(&s->mtx);
    if (s->count < s->max_count) {
        s->count++;
    }
    pthread_cond_signal(&s->cv);
    pthread_mutex_unlock(&s->mtx);
    return pdTRUE;
}

BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t xMutex, TickType_t xTicksToWait)
{
    return xSemaphoreTake(xMutex, xTicksToWait);
}

BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t xMutex)
{
    return xSemaphoreGive(xMutex);
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPriorityTaskWoken)
{
    if (pxHigherPriorityTaskWoken) *pxHigherPriorityTaskWoken = pdFALSE;
    return xSemaphoreGive(xSemaphore);
}

void vSemaphoreDelete(SemaphoreHandle_t xSemaphore)
{
    sim_sem_t *s = (sim_sem_t *)xSemaphore;
    if (!s) return;
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mtx);
    free(s);
}

/* ---- Queues ---- */

typedef struct {
    uint8_t        *buf;
    size_t          cap;
    size_t          item_sz;
    size_t          head;
    size_t          tail;
    size_t          len;
    pthread_mutex_t mtx;
    pthread_cond_t  cv_not_empty;
    pthread_cond_t  cv_not_full;
} sim_queue_t;

QueueHandle_t xQueueCreate(UBaseType_t uxQueueLength, UBaseType_t uxItemSize)
{
    if (uxQueueLength == 0U || uxItemSize == 0U) return NULL;
    sim_queue_t *q = (sim_queue_t *)calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->buf = (uint8_t *)calloc((size_t)uxQueueLength, (size_t)uxItemSize);
    if (!q->buf) {
        free(q);
        return NULL;
    }
    q->cap = uxQueueLength;
    q->item_sz = uxItemSize;
    pthread_mutex_init(&q->mtx, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&q->cv_not_empty, &ca);
    pthread_cond_init(&q->cv_not_full, &ca);
    pthread_condattr_destroy(&ca);
    return q;
}

BaseType_t xQueueSend(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait)
{
    sim_queue_t *q = (sim_queue_t *)xQueue;
    if (!q || !pvItemToQueue) return pdFALSE;
    pthread_mutex_lock(&q->mtx);
    struct timespec dl;
    if (xTicksToWait != 0U && xTicksToWait != portMAX_DELAY) {
        abs_timeout_mono(&dl, xTicksToWait);
    }
    while (q->len >= q->cap) {
        if (xTicksToWait == 0U) {
            pthread_mutex_unlock(&q->mtx);
            return pdFALSE;
        }
        int rc = (xTicksToWait == portMAX_DELAY)
            ? pthread_cond_wait(&q->cv_not_full, &q->mtx)
            : pthread_cond_timedwait(&q->cv_not_full, &q->mtx, &dl);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&q->mtx);
            return pdFALSE;
        }
    }
    memcpy(q->buf + q->tail * q->item_sz, pvItemToQueue, q->item_sz);
    q->tail = (q->tail + 1U) % q->cap;
    q->len++;
    pthread_cond_signal(&q->cv_not_empty);
    pthread_mutex_unlock(&q->mtx);
    return pdTRUE;
}

BaseType_t xQueueSendToBack(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait)
{
    return xQueueSend(xQueue, pvItemToQueue, xTicksToWait);
}

BaseType_t xQueueSendFromISR(QueueHandle_t xQueue, const void *pvItemToQueue, BaseType_t *pxHigherPriorityTaskWoken)
{
    if (pxHigherPriorityTaskWoken) *pxHigherPriorityTaskWoken = pdFALSE;
    return xQueueSend(xQueue, pvItemToQueue, 0U);
}

BaseType_t xQueueReceive(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait)
{
    sim_queue_t *q = (sim_queue_t *)xQueue;
    if (!q || !pvBuffer) return pdFALSE;
    pthread_mutex_lock(&q->mtx);
    struct timespec dl;
    if (xTicksToWait != 0U && xTicksToWait != portMAX_DELAY) {
        abs_timeout_mono(&dl, xTicksToWait);
    }
    while (q->len == 0U) {
        if (xTicksToWait == 0U) {
            pthread_mutex_unlock(&q->mtx);
            return pdFALSE;
        }
        int rc = (xTicksToWait == portMAX_DELAY)
            ? pthread_cond_wait(&q->cv_not_empty, &q->mtx)
            : pthread_cond_timedwait(&q->cv_not_empty, &q->mtx, &dl);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&q->mtx);
            return pdFALSE;
        }
    }
    memcpy(pvBuffer, q->buf + q->head * q->item_sz, q->item_sz);
    q->head = (q->head + 1U) % q->cap;
    q->len--;
    pthread_cond_signal(&q->cv_not_full);
    pthread_mutex_unlock(&q->mtx);
    return pdTRUE;
}

BaseType_t xQueueReset(QueueHandle_t xQueue)
{
    sim_queue_t *q = (sim_queue_t *)xQueue;
    if (!q) return pdFAIL;
    pthread_mutex_lock(&q->mtx);
    q->head = q->tail = q->len = 0U;
    pthread_cond_broadcast(&q->cv_not_full);
    pthread_mutex_unlock(&q->mtx);
    return pdPASS;
}

UBaseType_t uxQueueMessagesWaiting(QueueHandle_t xQueue)
{
    sim_queue_t *q = (sim_queue_t *)xQueue;
    if (!q) return 0U;
    pthread_mutex_lock(&q->mtx);
    UBaseType_t n = (UBaseType_t)q->len;
    pthread_mutex_unlock(&q->mtx);
    return n;
}

void vQueueDelete(QueueHandle_t xQueue)
{
    sim_queue_t *q = (sim_queue_t *)xQueue;
    if (!q) return;
    pthread_cond_destroy(&q->cv_not_empty);
    pthread_cond_destroy(&q->cv_not_full);
    pthread_mutex_destroy(&q->mtx);
    free(q->buf);
    free(q);
}
