#ifndef PORT_H
#define PORT_H

#include <stdint.h>
#include "task.h"

/* Configure SysTick and PendSV priorities, then launch first task via SVC. */
void port_start_scheduler(tcb_t *first_task);

/* Trigger a PendSV (yield request). */
void port_yield(void);

/*
 * Critical sections — save/restore PRIMASK.
 *
 * Usage:
 *   uint32_t key = port_enter_critical();
 *   // ... short protected section ...
 *   port_exit_critical(key);
 *
 * WHY save/restore instead of simply CPSIE I:
 *   Critical sections may nest. If an outer section already disabled
 *   interrupts, the inner section must NOT re-enable them on exit.
 *   Saving PRIMASK handles this correctly.
 */
static inline uint32_t port_enter_critical(void)
{
    uint32_t primask;
    __asm volatile (
        "MRS %0, PRIMASK \n"
        "CPSID I         \n"
        : "=r"(primask)
        :
        : "memory"
    );
    return primask;
}

static inline void port_exit_critical(uint32_t primask)
{
    __asm volatile (
        "MSR PRIMASK, %0 \n"
        :
        : "r"(primask)
        : "memory"
    );
}

/*
 * Returns 1 if executing inside an interrupt/exception handler (Handler mode),
 * or 0 if executing in normal Thread mode.
 *
 * IPSR[8:0] is 0 in Thread mode and non-zero (exception number) in Handler mode.
 */
static inline int port_in_isr(void)
{
    uint32_t ipsr;
    __asm volatile (
        "MRS %0, ipsr \n"
        : "=r"(ipsr)
    );
    return (ipsr & 0x1FFu) != 0u;
}

/* Enter low-power Wait-For-Interrupt state (used by Idle task). */
static inline void port_wfi(void)
{
    __asm volatile("wfi");
}

#endif /* PORT_H */