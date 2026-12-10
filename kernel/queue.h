#ifndef QUEUE_H
#define QUEUE_H

#include "list.h"
#include "rtos_err.h"
#include <stdint.h>

typedef struct {
    uint8_t    *storage;        /* Caller-owned buffer: capacity * item_size bytes */
    uint32_t    item_size;      /* Size of one message in bytes                    */
    uint32_t    capacity;       /* Maximum number of messages in buffer            */
    uint32_t    head;           /* Next read slot index                            */
    uint32_t    tail;           /* Next write slot index                           */
    uint32_t    count;          /* Current number of buffered messages             */
    list_node_t send_wait_list; /* Tasks blocked waiting to send (when full)       */
    list_node_t recv_wait_list; /* Tasks blocked waiting to receive (when empty)   */
} queue_t;

/* Initialise a static queue. storage must hold at least (item_size * capacity) bytes. */
rtos_err_t queue_init(queue_t *q, void *storage, uint32_t item_size, uint32_t capacity);

/* Task context: send a copy of 'item' (blocking up to timeout_ticks if full). */
rtos_err_t queue_send(queue_t *q, const void *item, uint32_t timeout_ticks);

/* Task context: receive a copy into 'item' (blocking up to timeout_ticks if empty). */
rtos_err_t queue_recv(queue_t *q, void *item, uint32_t timeout_ticks);

/* ISR-safe non-blocking variants (return RTOS_ERR_FULL / RTOS_ERR_EMPTY instead of blocking). */
rtos_err_t queue_send_from_isr(queue_t *q, const void *item);
rtos_err_t queue_recv_from_isr(queue_t *q, void *item);

/* Query current occupancy (thread-safe snapshot). */
uint32_t queue_count(const queue_t *q);

#endif /* QUEUE_H */