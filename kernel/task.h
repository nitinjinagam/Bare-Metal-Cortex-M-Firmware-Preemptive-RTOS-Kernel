#ifndef TASK_H
#define TASK_H

#include <stdint.h>

typedef enum {
    TASK_READY   = 0,
    TASK_RUNNING = 1,
    TASK_BLOCKED = 2,
    TASK_DELAYED = 3,
} task_state_t;

typedef struct task_tcb {
    uint32_t       *sp;            /* MUST be first — PendSV uses offset 0 */
    task_state_t    state;
    uint8_t         priority;
    uint8_t         base_priority;
    uint32_t        delay;
    const char     *name;
    uint32_t       *stack_base;
    uint32_t        stack_size;
} tcb_t;

/* Create a task.  stack[] is owned by the caller (static allocation). */
void task_create(tcb_t      *tcb,
                 void      (*entry)(void *arg),
                 void       *arg,
                 uint32_t   *stack,
                 uint32_t    stack_size,
                 uint8_t     priority,
                 const char *name);

/* Cooperative yield — sets PENDSVSET then returns. */
void task_yield(void);

/* Current running task pointer — set by the scheduler. */
extern tcb_t *g_current_task;

#endif /* TASK_H */