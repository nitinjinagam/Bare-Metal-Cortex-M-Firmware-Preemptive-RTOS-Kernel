#include "queue.h"
#include "port.h"
#include "sched.h"
#include "task.h"
#include <stddef.h>

/* Explicit byte copy — avoids libc memcpy dependency under -nostdlib -fno-builtin */
static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0u; i < len; i++) {
        dst[i] = src[i];
    }
}

static rtos_err_t queue_try_send_locked(queue_t *q, const void *item)
{
    /* Fast path 1: a receiver is already waiting (queue is guaranteed empty) */
    if (!list_is_empty(&q->recv_wait_list)) {
        tcb_t *receiver = CONTAINER_OF(list_head(&q->recv_wait_list), tcb_t, wait_node);
        copy_bytes((uint8_t *)receiver->wait_data, (const uint8_t *)item, q->item_size);
        receiver->wait_data   = NULL;
        receiver->wait_status = RTOS_OK;
        sched_unblock_task(receiver);
        return RTOS_OK;
    }

    /* Fast path 2: space available in ring buffer */
    if (q->count < q->capacity) {
        uint8_t *slot = q->storage + (q->tail * q->item_size);
        copy_bytes(slot, (const uint8_t *)item, q->item_size);
        q->tail = (q->tail + 1u) % q->capacity;
        q->count++;
        return RTOS_OK;
    }

    return RTOS_ERR_FULL;
}

static rtos_err_t queue_try_recv_locked(queue_t *q, void *item)
{
    if (q->count == 0u) {
        return RTOS_ERR_EMPTY;
    }

    /* Copy oldest item out of ring buffer */
    const uint8_t *slot = q->storage + (q->head * q->item_size);
    copy_bytes((uint8_t *)item, slot, q->item_size);
    q->head = (q->head + 1u) % q->capacity;
    q->count--;

    /* If a sender was blocked waiting for space, absorb its item into the freed slot */
    if (!list_is_empty(&q->send_wait_list)) {
        tcb_t *sender = CONTAINER_OF(list_head(&q->send_wait_list), tcb_t, wait_node);
        uint8_t *free_slot = q->storage + (q->tail * q->item_size);
        copy_bytes(free_slot, (const uint8_t *)sender->wait_data, q->item_size);
        q->tail = (q->tail + 1u) % q->capacity;
        q->count++;

        sender->wait_data   = NULL;
        sender->wait_status = RTOS_OK;
        sched_unblock_task(sender);
    }

    return RTOS_OK;
}

rtos_err_t queue_init(queue_t *q, void *storage, uint32_t item_size, uint32_t capacity)
{
    if (q == NULL || storage == NULL || item_size == 0u || capacity == 0u) {
        return RTOS_ERR_INVALID;
    }

    q->storage   = (uint8_t *)storage;
    q->item_size = item_size;
    q->capacity  = capacity;
    q->head      = 0u;
    q->tail      = 0u;
    q->count     = 0u;
    list_init(&q->send_wait_list);
    list_init(&q->recv_wait_list);
    return RTOS_OK;
}

rtos_err_t queue_send(queue_t *q, const void *item, uint32_t timeout_ticks)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: protects ring buffer indices, count, and wait lists.
     */
    uint32_t key = port_enter_critical();

    rtos_err_t err = queue_try_send_locked(q, item);
    if (err == RTOS_OK) {
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    /* Queue is full — save source pointer and block on send_wait_list */
    g_current_task->wait_data = (void *)item;
    sched_block_current(&q->send_wait_list, timeout_ticks);
    port_yield();
    port_exit_critical(key);

    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t queue_recv(queue_t *q, void *item, uint32_t timeout_ticks)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: protects ring buffer indices, count, and wait lists.
     */
    uint32_t key = port_enter_critical();

    rtos_err_t err = queue_try_recv_locked(q, item);
    if (err == RTOS_OK) {
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    /* Queue is empty — save destination pointer and block on recv_wait_list */
    g_current_task->wait_data = item;
    sched_block_current(&q->recv_wait_list, timeout_ticks);
    port_yield();
    port_exit_critical(key);

    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t queue_send_from_isr(queue_t *q, const void *item)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }

    uint32_t key = port_enter_critical();
    rtos_err_t err = queue_try_send_locked(q, item);
    port_exit_critical(key);
    return err;
}

rtos_err_t queue_recv_from_isr(queue_t *q, void *item)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }

    uint32_t key = port_enter_critical();
    rtos_err_t err = queue_try_recv_locked(q, item);
    port_exit_critical(key);
    return err;
}

uint32_t queue_count(const queue_t *q)
{
    if (q == NULL) {
        return 0u;
    }
    uint32_t key = port_enter_critical();
    uint32_t c = q->count;
    port_exit_critical(key);
    return c;
}