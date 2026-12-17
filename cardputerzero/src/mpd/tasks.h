/*
 * tasks.h -- what idf_compat.h has no need of elsewhere: FreeRTOS's static
 * tasks, as threads, for the Tab5's medialib.c and mpd.c. Included before
 * everything else in them, with vfs.h.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#define VFS_PATHS
#include "vfs.h"
#include "idf_compat.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t cv;
    uint32_t note;
    bool noted, over;
    void (*run)(void *);
    void *arg;
} StaticTask_t;
typedef StaticTask_t *TaskHandle_t;
typedef enum { eRunning, eDeleted } eTaskState;
enum { eSetValueWithOverwrite };
#define pdTRUE 1

TaskHandle_t xTaskCreateStatic(void (*run)(void *), const char *name, uint32_t stack, void *arg, int prio,
                               StackType_t *at, StaticTask_t *t);
/* Of the caller itself, and the last thing it does. */
void vTaskDelete(TaskHandle_t t);
eTaskState eTaskGetState(TaskHandle_t t);
uint32_t ulTaskNotifyTake(int clear, TickType_t wait);
void xTaskNotify(TaskHandle_t t, uint32_t value, int how);
#define uxTaskGetStackHighWaterMark(t) 0

/* mpd.c looks again every 10 ms whether the player has done as it was asked;
 * a millisecond is nothing here, and a client that adds an album waits for
 * each song. */
#define vTaskDelay(t) vTaskDelay((t) < 10 ? (t) : 1)

/* --- mpd.c's, of the player -------------------------------------------- */

/* The queue's paths as the volumes have them, and its cursor on what is
 * heard: the engine's is on what is being decoded, up to 24 s ahead. */
#define mpdq_path(i)        mpdside_queue_path(i)
#define playlist_current    mpdside_queue_at
/* Only from the player's own network (lan.h). */
#define accept(s, a, n)     mpdside_accept(s, a, n)
int mpdside_accept(int s, struct sockaddr *a, socklen_t *n);
int mpdside_port(void);
