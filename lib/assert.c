#include "assert.h"
#include "kprintf.h"

__attribute__((noreturn)) void panic(const char *msg, const char *file, int line) {
    /*
     * Use kprintf (polled TX). Interrupts may be in an unknown state.
     * We do NOT disable interrupts here — a future HardFault handler may
     * call panic() from within an exception, and we want UART to work.
     */
    kprintf_polled("\r\n*** PANIC ***\r\n");
    kprintf_polled("  Message : %s\r\n", msg);
    kprintf_polled("  File    : %s\r\n", file);
    kprintf_polled("  Line    : %d\r\n", line);
    kprintf_polled("Halting.\r\n");

    __asm volatile("cpsid i" ::: "memory");
    /* Spin forever. No return. */
    for (;;) { /* deliberate infinite loop */
        __asm volatile("wfi");
    }
}