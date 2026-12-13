#ifndef KPRINTF_H
#define KPRINTF_H

/* Minimal kernel printf. Supported: %d %u %x %s %c. No malloc, no libc. */
void kprintf(const char *fmt, ...);

/* Polled variant — safe inside fault handlers, panic(), and PRIMASK=1 sections. */
void kprintf_polled(const char *fmt, ...);

#endif /* KPRINTF_H */