/*
 * idf_compat.h -- what the Tab5's decoder files use of ESP-IDF and
 * FreeRTOS, on Linux: the headers beside this one are all this one.
 *
 * Only what ../m5tab5/main's files built here call, and real where it
 * matters: the locks are pthread mutexes (texttest's stand-ins do
 * nothing, since a test has one thread). Memory is one heap here, so the
 * capabilities are ignored.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- esp_err.h ------------------------------------------------------- */
typedef int esp_err_t;
#define ESP_OK                      0
#define ESP_FAIL                    -1
#define ESP_ERR_NO_MEM              0x101
#define ESP_ERR_INVALID_ARG         0x102
#define ESP_ERR_INVALID_STATE       0x103
#define ESP_ERR_INVALID_SIZE        0x104
#define ESP_ERR_NOT_FOUND           0x105
#define ESP_ERR_NOT_SUPPORTED       0x106
#define ESP_ERR_TIMEOUT             0x107
#define ESP_ERR_INVALID_RESPONSE    0x108
const char *esp_err_to_name(esp_err_t e);

/* --- esp_log.h: to stderr, at compat_log_level and worse -------------- */
typedef enum {
    ESP_LOG_NONE, ESP_LOG_ERROR, ESP_LOG_WARN, ESP_LOG_INFO, ESP_LOG_DEBUG,
} esp_log_level_t;
extern esp_log_level_t compat_log_level;
void compat_log(esp_log_level_t level, const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
/* Per-tag levels quiet one line of esp_audio_codec's, which is not here. */
static inline esp_log_level_t esp_log_level_get(const char *tag) { (void)tag; return compat_log_level; }
static inline void esp_log_level_set(const char *tag, esp_log_level_t l) { (void)tag; (void)l; }
/* "" beside the format: a literal, as IDF's macros need (CLAUDE.md). */
#define ESP_LOGE(tag, fmt, ...) compat_log(ESP_LOG_ERROR, tag, "" fmt, ##__VA_ARGS__)
#define ESP_LOGW(tag, fmt, ...) compat_log(ESP_LOG_WARN,  tag, "" fmt, ##__VA_ARGS__)
#define ESP_LOGI(tag, fmt, ...) compat_log(ESP_LOG_INFO,  tag, "" fmt, ##__VA_ARGS__)
#define ESP_LOGD(tag, fmt, ...) compat_log(ESP_LOG_DEBUG, tag, "" fmt, ##__VA_ARGS__)

/* --- esp_timer.h, esp_cpu.h ------------------------------------------- */
static inline int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* --- esp_random.h ------------------------------------------------------ */
uint32_t esp_random(void);

/* --- esp_attr.h, esp_heap_caps.h --------------------------------------- */
#define IRAM_ATTR
#define DRAM_ATTR
#define EXT_RAM_BSS_ATTR
#define MALLOC_CAP_8BIT             (1 << 2)
#define MALLOC_CAP_DMA              (1 << 3)
#define MALLOC_CAP_SPIRAM           (1 << 10)
#define MALLOC_CAP_INTERNAL         (1 << 11)
static inline void *heap_caps_malloc(size_t n, uint32_t caps) { (void)caps; return malloc(n); }
static inline void *heap_caps_calloc(size_t n, size_t sz, uint32_t caps) { (void)caps; return calloc(n, sz); }
static inline void *heap_caps_realloc(void *p, size_t n, uint32_t caps) { (void)caps; return realloc(p, n); }
static inline size_t heap_caps_get_free_size(uint32_t caps) { (void)caps; return 0; }   /* for a log */
static inline void heap_caps_free(void *p) { free(p); }

/* --- FreeRTOS ----------------------------------------------------------- */
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef unsigned char StackType_t;
#define pdTRUE                      1
#define pdFALSE                     0
#define pdPASS                      1
#define portMAX_DELAY               0xFFFFFFFFu
#define pdMS_TO_TICKS(ms)           ((TickType_t)(ms))      /* a tick is 1 ms */

static inline void vTaskDelay(TickType_t t)
{
    const struct timespec d = { (time_t)(t / 1000), (long)(t % 1000) * 1000000 };
    nanosleep(&d, NULL);
}
/* The stack's low end, for netdec.c's check of what is left of it. */
static inline StackType_t *xTaskGetStackStart(void *task)
{
    (void)task;
    pthread_attr_t a;
    void *low = NULL;
    size_t n = 0;
    if (pthread_getattr_np(pthread_self(), &a) == 0) {
        pthread_attr_getstack(&a, &low, &n);
        pthread_attr_destroy(&a);
    }
    return (StackType_t *)low;
}
static inline TickType_t xTaskGetTickCount(void) { return (TickType_t)(esp_timer_get_time() / 1000); }

/* A mutex. Waits for ever or not at all: no file built here asks for
 * anything between, and one that does must get a timed wait first. */
typedef pthread_mutex_t *SemaphoreHandle_t;
typedef pthread_mutex_t StaticSemaphore_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *s)
{
    pthread_mutex_init(s, NULL);
    return s;
}
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    StaticSemaphore_t *s = (StaticSemaphore_t *)malloc(sizeof *s);
    return s ? xSemaphoreCreateMutexStatic(s) : NULL;
}
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    return (wait ? pthread_mutex_lock(s) : pthread_mutex_trylock(s)) == 0;
}
static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { return pthread_mutex_unlock(s) == 0; }
static inline void vSemaphoreDelete(SemaphoreHandle_t s) { pthread_mutex_destroy(s); free(s); }

static inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex(void)
{
    SemaphoreHandle_t s = (SemaphoreHandle_t)malloc(sizeof *s);
    if (!s) return NULL;
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(s, &a);
    pthread_mutexattr_destroy(&a);
    return s;
}
#define xSemaphoreTakeRecursive(s, wait) xSemaphoreTake(s, wait)
#define xSemaphoreGiveRecursive(s)       xSemaphoreGive(s)

typedef pthread_mutex_t portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
#define portENTER_CRITICAL(m)       pthread_mutex_lock(m)
#define portEXIT_CRITICAL(m)        pthread_mutex_unlock(m)
#define taskENTER_CRITICAL(m)       pthread_mutex_lock(m)
#define taskEXIT_CRITICAL(m)        pthread_mutex_unlock(m)

/* --- driver/i2c_master.h: named by storage.h, used by nothing here ------ */
typedef void *i2c_master_bus_handle_t;
typedef void *i2c_master_dev_handle_t;

#ifdef __cplusplus
}
#endif
