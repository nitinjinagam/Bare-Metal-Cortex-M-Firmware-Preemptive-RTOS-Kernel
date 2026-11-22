#ifndef UART_H
#define UART_H

#include <stdint.h>

/*
 * UART0 on LM3S6965: base 0x4000C000, IRQ 5, NVIC IRQn = 5.
 * System clock assumed 12 MHz. Baud 115200.
 */

void uart0_init(void);

/* Polled (blocking) TX — always available, used early and by panic(). */
void uart0_putc_polled(char c);
void uart0_puts_polled(const char *s);

/* Interrupt-driven TX (non-blocking): enqueue into TX ring buffer.
   Returns 0 on success, -1 if TX buffer is full (caller must retry or drop). */
int  uart0_putc(char c);

/* Interrupt-driven RX: dequeue from RX ring buffer.
   Returns 0 on success, -1 if RX buffer empty. */
int  uart0_getc(char *c);

/* Called from your interrupt vector table entry for UART0 */
void UART0_IRQHandler(void);

#endif /* UART_H */