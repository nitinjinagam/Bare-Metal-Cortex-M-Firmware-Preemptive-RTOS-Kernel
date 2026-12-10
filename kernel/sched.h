#ifndef SCHED_H
#define SCHED_H

#include "task.h"
#include <stdint.h>

#define MAX_TASKS 8

/* Initialise all scheduler data structures. Call once before creating tasks. */
void sched_init(void);

/* Add a task to the appropriate ready list based on its priority. */
void sched_add_task(tcb_t *tcb);

/* Remove a task from the ready list (e.g., when blocking or delaying). */
void sched_remove_task(tcb_t *tcb);

/* Called by PendSV — returns the next task to run using SCHED_RR scheduling algo. O(1). */
tcb_t *sched_pick_next(void);

/* Called from SysTick_Handler every tick.
 * - Decrements the current task's time slice; triggers PendSV if expired
 * - Walks the delay list and wakes tasks whose wake_tick has been reached */ 
void sched_tick(void);

/* Move a task from the ready list to the delay list and sets target_tick or wake_tick */
void sched_delay_task(tcb_t *tcb, uint32_t ticks);

/* Move a task from the delay list back to its ready list. */
void sched_wake_task(tcb_t *tcb);

/* Returns a pointer to the idle task TCB (created internally by sched_init). */
tcb_t *sched_get_idle_task(void);

/* Insert 'task' into 'wait_list' ordered by priority (lower number = head).
 * Equal-priority tasks are placed FIFO (after existing equal-priority tasks). */
void sched_wait_list_insert(list_node_t *wait_list, tcb_t *task);

/* Block g_current_task on 'wait_list' with an optional timeout in ticks
 * (use RTOS_WAIT_FOREVER for no timeout; caller handles timeout == 0).
 * Caller is responsible for calling port_yield() before leaving its critical section. */
void sched_block_current(list_node_t *wait_list, uint32_t timeout_ticks);

/* Unblock 'task' from any wait_list and delay_list, place it back on its
 * ready list, and trigger PendSV if it outranks g_current_task. */
void sched_unblock_task(tcb_t *task);

/* Change 'task->priority' to 'new_prio' safely across ready/running/blocked/delayed
 * states, updating ready_bitmap, ready_lists, or wait_list ordering as needed. */
void sched_set_priority(tcb_t *task, uint8_t new_prio);

#endif /* SCHED_H */