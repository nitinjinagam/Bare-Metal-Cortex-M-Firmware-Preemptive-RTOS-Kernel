#include "assert.h"
#include "kprintf.h"

__attribute__((noreturn)) void panic(const char *msg, const char *file, int line) {
    /*
     * Use kprintf (polled TX). Interrupts may be in an unknown state.
     * We do NOT disable interrupts here — a future HardFault handler may
     * call panic() from within an exception, and we want UART to work.
     */
    kprintf("\r\n*** PANIC ***\r\n");
    kprintf("  Message : %s\r\n", msg);
    kprintf("  File    : %s\r\n", file);
    kprintf("  Line    : %d\r\n", line);
    kprintf("Halting.\r\n");

    /* Spin forever. No return. */
    for (;;) { /* deliberate infinite loop */
    }
}