#include "mutex.h"
#include "port.h"
#include "sched.h"
#include <stddef.h>

/*
 * Walk the dependency chain (waiter -> mutex -> owner -> waiting_mutex -> ...)
 * and boost priorities transitively (handles A -> B -> C chains).
 * Bounded by MAX_TASKS so even a user-created deadlock cycle cannot hang.
 *
 * Caller MUST hold critical section.
 */

// perform a single branch dfs on the mutexes that need to be freed
// owners of these mutexes will get a boosted prio 
static void mutex_boost_chain(mutex_t *start_mutex, uint8_t boost_prio)
{
    mutex_t *curr_m = start_mutex;

    // check for max length of the chain, which can also check to avoid deadlocks
    for (int depth = 0; depth < MAX_TASKS && curr_m != NULL; depth++) {
        if (!curr_m->inherit_prio) {
            break;
        }

        // if the tasks prio is already higher then we dont need to check further
        tcb_t *owner = curr_m->owner;
        if (owner == NULL || owner->priority <= boost_prio) {
            break; /* Owner already has equal or higher urgency */
        }

        // else we make the prio of task higher
        sched_set_priority(owner, boost_prio);

        /* Continue transitively if owner is itself blocked on another mutex */
        // move to the next mutex that need to be freed
        curr_m = owner->waiting_mutex;
    }
}

/*
 * Recalculate 'task' priority from its base_priority and the highest-priority
 * waiter across all mutexes it currently holds. If 'task' is blocked on another
 * mutex, propagate the recalculation up that chain as well.
 *
 * Caller MUST hold critical section.
 */

// when any prio task gets timeouted, we need to recalculate the prio;s of
// all the tasks that caused this.
static void mutex_recalc_chain(tcb_t *task)
{
    for (int depth = 0; depth < MAX_TASKS && task != NULL; depth++) {

        // mark the base prio as the best for now
        uint8_t best_prio = task->base_priority;

        // loop through all the held mutexes of this task
        list_node_t *node = task->held_mutexes.next;
        while (node != &task->held_mutexes) {

            mutex_t *hm = CONTAINER_OF(node, mutex_t, held_node);
            // check if there is waitlist for the current held mutex
            // if there is then get the highest prio among the waitlisted for that mutex
            if (hm->inherit_prio && !list_is_empty(&hm->wait_list)) {
                tcb_t *top = CONTAINER_OF(list_head(&hm->wait_list), tcb_t, wait_node);

                // compare and undate best case prio 
                if (top->priority < best_prio) {
                    best_prio = top->priority;
                }
            }
            node = node->next;
        }

        // if best case prio is same as tasks current prio 
        // so we exit
        if (best_prio == task->priority) {
            break; /* No change — rest of chain is already consistent */
        }

        // if the best case prio is better then update
        // now the prio of the task owning the mutex which caused the trigger is recalc'ed
        sched_set_priority(task, best_prio);

        // now we move to the task who is the owner of the mutex which the current task is waiting for
        // and recal the prio for that as well
        if (task->waiting_mutex != NULL && task->waiting_mutex->inherit_prio) {
            task = task->waiting_mutex->owner;
        } else {
            break;
        }
    }
}

/* Hook invoked by sched_tick() if a task times out while waiting on a mutex */
static void mutex_timeout_cleanup(tcb_t *task)
{
    mutex_t *m = task->waiting_mutex;
    task->waiting_mutex = NULL;
    if (m != NULL && m->owner != NULL) {
        mutex_recalc_chain(m->owner);
    }
}

rtos_err_t mutex_init(mutex_t *m)
{
    return mutex_init_ex(m, 1u);
}

rtos_err_t mutex_init_ex(mutex_t *m, uint8_t inherit_prio)
{
    if (m == NULL) {
        return RTOS_ERR_INVALID;
    }

    m->owner        = NULL;
    m->inherit_prio = inherit_prio ? 1u : 0u;
    list_init(&m->wait_list);
    list_init(&m->held_node);
    return RTOS_OK;
}

rtos_err_t mutex_lock(mutex_t *m, uint32_t timeout_ticks)
{
    // check if mutex exists
    if (m == NULL) {
        return RTOS_ERR_INVALID;
    }

    // checks if any hardware interrupt is running
    // ISR's cannot own any mutexes as it has no tcb so we exit
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: protects m->owner, m->wait_list, held_mutexes,
     * and priority inheritance chain updates.
     */
    uint32_t key = port_enter_critical();

    // task already owns the mutex so we exit
    if (m->owner == g_current_task) {
        port_exit_critical(key);
        return RTOS_ERR_DEADLOCK;
    }

    // check if mutex is free
    // if yes assign to task add the mutex to tasks held mutexes list and exit
    if (m->owner == NULL) {
        /* Mutex is free — acquire immediately */
        m->owner = g_current_task;
        list_append(&g_current_task->held_mutexes, &m->held_node);
        port_exit_critical(key);
        return RTOS_OK;
    }

    // mutex is busy but user mentioned dont wait for mutex
    // so we exit
    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    /* Mutex is held by another task — block and apply priority inheritance */

    // mark which mutex task is waiting on 
    g_current_task->waiting_mutex   = m;
    // mark a cleanup hook incase timeout triggers
    g_current_task->wait_timeout_cb = mutex_timeout_cleanup;
    // add the task to wait list and delay list
    sched_block_current(&m->wait_list, timeout_ticks);

    // perform transitive priority inheritance
    mutex_boost_chain(m, g_current_task->priority);

    // then give up cpu
    port_yield();
    port_exit_critical(key);

    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t mutex_unlock(mutex_t *m)
{

    // check if mutex exists
    if (m == NULL) {
        return RTOS_ERR_INVALID;
    }

    // checks if any hardware interrupt is running
    // ISR's cannot own any mutexes as it has no tcb so we exit
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: verifies ownership, restores owner's priority,
     * and hands ownership directly to highest-priority waiter.
     */
    uint32_t key = port_enter_critical();

    // task doesnt own the mutex so we cant unlock 
    // so we exit
    if (m->owner != g_current_task) {
        port_exit_critical(key);
        return RTOS_ERR_NOT_OWNER;
    }

    /* Detach mutex from current owner and restore its priority */

    // we remove this mutex from tasks held mutexes as it can hold multiple
    list_remove(&m->held_node);

    // then recalculate the prio of current and other tasks based on other held mutexes
    mutex_recalc_chain(g_current_task);

    // if no other tasks are waiting for this mutex set the owner to null
    if (list_is_empty(&m->wait_list)) {
        m->owner = NULL;
    } else { // else perform direct handoff
        /* Direct ownership handoff to highest-priority waiter */

        // get the highest prio task in wait list
        tcb_t *waiter = CONTAINER_OF(list_head(&m->wait_list), tcb_t, wait_node);
        waiter->waiting_mutex = NULL;
        waiter->wait_status   = RTOS_OK;

        // make it the owner
        m->owner = waiter;
        // add this mutex to waiting tasks held mutexes list
        list_append(&waiter->held_mutexes, &m->held_node);

        // remove it from wait list and delay list and add to ready list
        sched_unblock_task(waiter);
    }

    port_exit_critical(key);
    return RTOS_OK;
}