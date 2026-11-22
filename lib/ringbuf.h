#ifndef RINGBUF_H
#define RINGBUF_H

#include <stdint.h>
#include <stddef.h>

/*
 * Power-of-2 sized byte ring buffer.
 * Capacity must be a power of 2 so the mask trick works.
 * NOT thread-safe by itself — the UART ISR and main code share it,
 * so the caller must disable the relevant interrupt around multi-step ops.
 */
typedef struct {
    uint8_t  *buf;      /* pointer to backing array             */
    uint32_t  mask;     /* capacity - 1  (capacity must be 2^n) */
    volatile uint32_t head;  /* next write index */
    volatile uint32_t tail;  /* next read  index */
} ringbuf_t;

void     rb_init  (ringbuf_t *rb, uint8_t *buf, uint32_t capacity);
int      rb_put   (ringbuf_t *rb, uint8_t byte);   /* 0 = ok, -1 = full  */
int      rb_get   (ringbuf_t *rb, uint8_t *byte);  /* 0 = ok, -1 = empty */
uint32_t rb_count (const ringbuf_t *rb);
int      rb_full  (const ringbuf_t *rb);
int      rb_empty (const ringbuf_t *rb);

#endif /* RINGBUF_H */