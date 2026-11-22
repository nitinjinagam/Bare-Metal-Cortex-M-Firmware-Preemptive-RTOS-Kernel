#ifndef KPRINTF_H
#define KPRINTF_H

/* Minimal kernel printf. Supported: %d %u %x %s %c. No malloc, no libc. */
void kprintf(const char *fmt, ...);

#endif /* KPRINTF_H */