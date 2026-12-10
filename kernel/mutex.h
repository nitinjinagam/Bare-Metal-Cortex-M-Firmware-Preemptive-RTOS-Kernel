#ifndef MUTEX_H
#define MUTEX_H

#include "list.h"
#include "rtos_err.h"
#include "task.h"
#include <stdint.h>

typedef struct mutex {
    tcb_t      *owner;        /* Task currently holding the mutex, or NULL  */
    list_node_t wait_list;    /* Priority-ordered list of blocked tasks     */
    list_node_t held_node;    /* Link inside owner->held_mutexes            */
    uint8_t     inherit_prio; /* 1 = priority inheritance enabled, 0 = off  */
} mutex_t;

/* Initialise mutex with priority inheritance enabled (standard mode). */
rtos_err_t mutex_init(mutex_t *m);

/* Initialise mutex with configurable priority inheritance (1 = on, 0 = off).
 * Use inherit_prio = 0 only for priority-inversion comparison demos. */
rtos_err_t mutex_init_ex(mutex_t *m, uint8_t inherit_prio);

/* Lock the mutex (blocking up to timeout_ticks if held by another task).
 * Non-recursive: returns RTOS_ERR_DEADLOCK if g_current_task already owns it.
 * Returns RTOS_ERR_ISR if called from interrupt context. */
rtos_err_t mutex_lock(mutex_t *m, uint32_t timeout_ticks);

/* Unlock the mutex. Only the owning task may unlock (else RTOS_ERR_NOT_OWNER).
 * Restores owner's priority and transfers ownership to highest-priority waiter. */
rtos_err_t mutex_unlock(mutex_t *m);

#endif /* MUTEX_H */