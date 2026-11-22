#ifndef SYSTICK_H
#define SYSTICK_H

#include <stdint.h>

/* Initialize SysTick at 1 kHz (1 ms per tick). Enables interrupt. */
void systick_init(void);

/* Returns the current tick count (ms since systick_init). Wraps at 2^32. */
uint32_t systick_get_ticks(void);

/* Called by your SysTick vector table entry */
void SysTick_Handler(void);

#endif /* SYSTICK_H */