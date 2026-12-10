#ifndef RTOS_ERR_H
#define RTOS_ERR_H

#include <stdint.h>

/* Special timeout values */
#define RTOS_NO_WAIT 0u
#define RTOS_WAIT_FOREVER 0xFFFFFFFFu

typedef enum {
    RTOS_OK = 0,             /* Operation succeeded                       */
    RTOS_ERR_TIMEOUT = -1,   /* Timed out (or unavailable with NO_WAIT)   */
    RTOS_ERR_INVALID = -2,   /* NULL pointer or invalid argument          */
    RTOS_ERR_ISR = -3,       /* Illegal call from interrupt context       */
    RTOS_ERR_NOT_OWNER = -4, /* Mutex unlock attempted by non-owner task  */
    RTOS_ERR_DEADLOCK = -5,  /* Task attempted to re-lock mutex it owns   */
    RTOS_ERR_FULL = -6,      /* Queue or semaphore at maximum capacity    */
    RTOS_ERR_EMPTY = -7,     /* Queue or semaphore empty in _from_isr     */
} rtos_err_t;

#endif /* RTOS_ERR_H */