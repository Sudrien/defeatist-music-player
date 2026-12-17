/* SPDX-License-Identifier: MIT */
#include "tasks.h"
#undef vTaskDelay

static _Thread_local TaskHandle_t t_self;

static void *enter(void *p)
{
    t_self = p;
    t_self->run(t_self->arg);
    return NULL;
}

TaskHandle_t xTaskCreateStatic(void (*run)(void *), const char *name, uint32_t stack, void *arg, int prio,
                               StackType_t *at, StaticTask_t *t)
{
    (void)stack; (void)prio; (void)at;
    memset(t, 0, sizeof *t);
    pthread_mutex_init(&t->m, NULL);
    pthread_cond_init(&t->cv, NULL);
    t->run = run;
    t->arg = arg;
    pthread_t id;
    if (pthread_create(&id, NULL, enter, t) != 0) return NULL;
    pthread_setname_np(id, name);
    pthread_detach(id);
    return t;
}

void vTaskDelete(TaskHandle_t t)
{
    (void)t;
    pthread_mutex_lock(&t_self->m);
    t_self->over = true;
    pthread_mutex_unlock(&t_self->m);
}

eTaskState eTaskGetState(TaskHandle_t t)
{
    pthread_mutex_lock(&t->m);
    const bool over = t->over;
    pthread_mutex_unlock(&t->m);
    return over ? eDeleted : eRunning;
}

uint32_t ulTaskNotifyTake(int clear, TickType_t wait)
{
    (void)clear; (void)wait;        /* always, and for ever */
    TaskHandle_t t = t_self;
    pthread_mutex_lock(&t->m);
    while (!t->noted) pthread_cond_wait(&t->cv, &t->m);
    t->noted = false;
    const uint32_t v = t->note;
    pthread_mutex_unlock(&t->m);
    return v;
}

void xTaskNotify(TaskHandle_t t, uint32_t value, int how)
{
    (void)how;
    pthread_mutex_lock(&t->m);
    t->note = value;
    t->noted = true;
    pthread_mutex_unlock(&t->m);
    pthread_cond_signal(&t->cv);
}
