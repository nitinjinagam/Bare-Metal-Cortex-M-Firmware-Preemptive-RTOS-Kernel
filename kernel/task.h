#ifndef TASK_H
#define TASK_H

#include "list.h"
#include <stdint.h>


/* Default time slice in ticks for round-robin among equal-priority tasks */
#define DEFAULT_TIME_SLICE 5
/* Number of fixed priority levels (0 = highest, 7 = lowest) */
#define NUM_PRIORITIES 8

typedef enum {
    TASK_READY = 0,
    TASK_RUNNING = 1,
    TASK_BLOCKED = 2,
    TASK_DELAYED = 3,
    TASK_SUSPENDED = 4,
} task_state_t;

typedef struct task_tcb {
    uint32_t *sp; /* MUST be first — PendSV uses offset 0 */
    task_state_t state;
    uint8_t priority;          /* current (possibly inherited) priority */
    uint8_t base_priority;     /* original assigned priority            */
    uint8_t time_slice;        /* remaining ticks in current slice      */
    uint8_t time_slice_reload; /* configured time slice length      */
    uint32_t delay;            /* (legacy — can keep for compat)        */
    uint32_t wake_tick;        /* tick at which a delayed task wakes    */
    list_node_t ready_node;    /* node in a ready list or delay list    */
    const char *name;
    uint32_t *stack_base;
    uint32_t stack_size;
} tcb_t;

/* Create a task.  stack[] is owned by the caller (static allocation). */
void task_create(tcb_t *tcb, void (*entry)(void *arg), void *arg, uint32_t *stack, uint32_t stack_size,
                 uint8_t priority, uint8_t time_slice, const char *name);

/* Cooperative yield — sets PENDSVSET then returns. */
void task_yield(void);

/* Delay the calling task for 'ticks' SysTick periods. */
void task_delay(uint32_t ticks);

/* Current running task pointer — set by the scheduler. */
extern tcb_t *g_current_task;

#endif /* TASK_H */