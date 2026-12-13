#ifndef TASK_H
#define TASK_H

#include "list.h"
#include <stdint.h>


/* Default time slice in ticks for round-robin among equal-priority tasks */
#define DEFAULT_TIME_SLICE 5
/* Number of fixed priority levels (0 = highest, 7 = lowest) */
#define NUM_PRIORITIES 8

/* Stack robustness constants */
#define STACK_CANARY_MAGIC 0xDEADC0DEu
#define STACK_PAINT_WORD   0xA5A5A5A5u
#define STACK_CANARY_WORDS 2u /* 8 bytes at stack_base[0..1] */

typedef enum {
    TASK_READY = 0,
    TASK_RUNNING = 1,
    TASK_BLOCKED = 2,
    TASK_DELAYED = 3,
    TASK_SUSPENDED = 4,
} task_state_t;

/* Forward declaration — mutex_t is defined in mutex.h */
struct mutex;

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
    list_node_t wait_node;         /* node in a semaphore/mutex/queue wait_list  */
    list_node_t *wait_list;         /* wait_list sentinel currently blocked on    */
    struct mutex *waiting_mutex;     /* mutex blocked on (for transitive PI walk)  */
    list_node_t held_mutexes;      /* sentinel list of mutexes owned by task     */
    void *wait_data;         /* message buffer pointer for queue handoff   */
    volatile int32_t wait_status;      /* rtos_err_t result set before unblocking    */
    void (*wait_timeout_cb)(struct task_tcb *task); /* mutex timeout hook  */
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

/* Check stack canary words and SP lower bound for 'tcb'. Calls panic() on overflow. */
void task_check_stack_canary(const tcb_t *tcb);

/* Return peak stack usage in bytes (excluding reserved canary words). */
uint32_t task_stack_high_water_mark(const tcb_t *tcb);

/* Current running task pointer — set by the scheduler. */
extern tcb_t *g_current_task;

#endif /* TASK_H */