#ifndef SEM_H
#define SEM_H

#include "list.h"
#include "rtos_err.h"
#include <stdint.h>

typedef struct {
    uint32_t    count;
    uint32_t    max_count;
    list_node_t wait_list; /* priority-ordered list of blocked tasks */
} sem_t;

/* Initialise a counting semaphore with initial_count <= max_count (max_count > 0). */
rtos_err_t sem_init(sem_t *sem, uint32_t initial_count, uint32_t max_count);

/* Task context: decrement count or block up to timeout_ticks (0 = NO_WAIT,
 * RTOS_WAIT_FOREVER = infinite). Returns RTOS_ERR_ISR if called from an ISR. */
rtos_err_t sem_take(sem_t *sem, uint32_t timeout_ticks);

/* Task context: increment count or directly hand off to highest-priority waiter.
 * Returns RTOS_ERR_ISR if called from an ISR. */
rtos_err_t sem_give(sem_t *sem);

/* ISR-safe non-blocking variants. */
rtos_err_t sem_take_from_isr(sem_t *sem);
rtos_err_t sem_give_from_isr(sem_t *sem);

#endif /* SEM_H */