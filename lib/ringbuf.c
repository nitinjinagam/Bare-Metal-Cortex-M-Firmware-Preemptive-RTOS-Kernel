#include "ringbuf.h"

void rb_init(ringbuf_t *rb, uint8_t *buf, uint32_t capacity)
{
    /* capacity must be a power of 2 */
    rb->buf  = buf;
    rb->mask = capacity - 1u;
    rb->head = 0u;
    rb->tail = 0u;
}

int rb_put(ringbuf_t *rb, uint8_t byte)
{
    if (rb_full(rb)) return -1;
    rb->buf[rb->head & rb->mask] = byte;
    rb->head++;          /* intentional unsigned wraparound */
    return 0;
}

int rb_get(ringbuf_t *rb, uint8_t *byte)
{
    if (rb_empty(rb)) return -1;
    *byte = rb->buf[rb->tail & rb->mask];
    rb->tail++;
    return 0;
}

uint32_t rb_count(const ringbuf_t *rb)
{
    return rb->head - rb->tail;   /* wraps correctly with unsigned math */
}

int rb_full(const ringbuf_t *rb)
{
    return rb_count(rb) > rb->mask;
}

int rb_empty(const ringbuf_t *rb)
{
    return rb->head == rb->tail;
}