#include "sem.h"
#include "port.h"
#include "sched.h"
#include "task.h"
#include <stddef.h>

static rtos_err_t sem_give_internal(sem_t *sem)
{
    /*
     * CRITICAL SECTION: protects sem->count and sem->wait_list against
     * concurrent task and ISR calls.
     */
    uint32_t key = port_enter_critical();

    if (!list_is_empty(&sem->wait_list)) {
        /* Direct handoff to highest-priority waiter (head of wait_list).
         * Do NOT increment sem->count — token transfers directly to waiter. */
        tcb_t *waiter = CONTAINER_OF(list_head(&sem->wait_list), tcb_t, wait_node);
        waiter->wait_status = RTOS_OK;
        sched_unblock_task(waiter);
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (sem->count >= sem->max_count) {
        port_exit_critical(key);
        return RTOS_ERR_FULL;
    }

    sem->count++;
    port_exit_critical(key);
    return RTOS_OK;
}

rtos_err_t sem_init(sem_t *sem, uint32_t initial_count, uint32_t max_count)
{
    if (sem == NULL || max_count == 0u || initial_count > max_count) {
        return RTOS_ERR_INVALID;
    }

    sem->count     = initial_count;
    sem->max_count = max_count;
    list_init(&sem->wait_list);
    return RTOS_OK;
}

rtos_err_t sem_take(sem_t *sem, uint32_t timeout_ticks)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: atomically checks sem->count and, if zero,
     * moves g_current_task onto wait_list before an ISR can give.
     */
    uint32_t key = port_enter_critical();

    if (sem->count > 0u) {
        sem->count--;
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    sched_block_current(&sem->wait_list, timeout_ticks);
    port_yield();
    port_exit_critical(key);

    /* Resumes here after PendSV performs context switch back to this task */
    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t sem_give(sem_t *sem)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }
    return sem_give_internal(sem);
}

rtos_err_t sem_take_from_isr(sem_t *sem)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }

    uint32_t key = port_enter_critical();
    if (sem->count > 0u) {
        sem->count--;
        port_exit_critical(key);
        return RTOS_OK;
    }
    port_exit_critical(key);
    return RTOS_ERR_EMPTY;
}

rtos_err_t sem_give_from_isr(sem_t *sem)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }
    return sem_give_internal(sem);
}