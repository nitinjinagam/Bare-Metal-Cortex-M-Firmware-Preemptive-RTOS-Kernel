#include "kprintf.h"
#include "uart.h"
#include <stdarg.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static void kputc(char c) {
    (void)uart0_putc(c);
}

static void kputc_poll(char c) {
    uart0_putc_polled(c);
}

static void kputs(void (*putc_fn)(char), const char *s) {
    if (!s) {
        s = "(null)";
    }
    while (*s) {
        putc_fn(*s++);
    }
}

static void kprint_uint(void (*putc_fn)(char), uint32_t val, uint32_t base, int upper, int width, char pad) {
    static const char digits_lower[] = "0123456789abcdef";
    static const char digits_upper[] = "0123456789ABCDEF";
    const char *digits = upper ? digits_upper : digits_lower;

    char buf[16];
    int i = 0;

    if (val == 0u) {
        buf[i++] = '0';
    } else {
        while (val > 0u && i < (int)sizeof(buf)) {
            buf[i++] = digits[val % base];
            val /= base;
        }
    }

    while (i < width && i < (int)sizeof(buf)) {
        buf[i++] = pad;
    }

    while (i > 0) {
        putc_fn(buf[--i]);
    }
}

/* ------------------------------------------------------------------ */
/*  kprintf                                                             */
/* ------------------------------------------------------------------ */

static void kvprintf(void (*putc_fn)(char), const char *fmt, va_list args) {
    while (*fmt) {
        if (*fmt != '%') {
            putc_fn(*fmt++);
            continue;
        }

        fmt++; /* skip '%' */

        char pad = ' ';
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }

        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }

        switch (*fmt++) {
        case 'd': {
            int val = va_arg(args, int);
            if (val < 0) {
                putc_fn('-');
                uint32_t mag = (uint32_t)(-(int32_t)val);
                kprint_uint(putc_fn, mag, 10u, 0, (width > 0) ? (width - 1) : 0, pad);
            } else {
                kprint_uint(putc_fn, (uint32_t)val, 10u, 0, width, pad);
            }
            break;
        }
        case 'u':
            kprint_uint(putc_fn, va_arg(args, uint32_t), 10u, 0, width, pad);
            break;
        case 'x':
            kprint_uint(putc_fn, va_arg(args, uint32_t), 16u, 0, width, pad);
            break;
        case 'X':
            kprint_uint(putc_fn, va_arg(args, uint32_t), 16u, 1, width, pad);
            break;
        case 's':
            kputs(putc_fn, va_arg(args, const char *));
            break;
        case 'c':
            putc_fn((char)va_arg(args, int));
            break;
        case '%':
            putc_fn('%');
            break;
        default:
            putc_fn('?');
            break;
        }
    }
}

void kprintf(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    kvprintf(kputc, fmt, args);
    va_end(args);
}

void kprintf_polled(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    kvprintf(kputc_poll, fmt, args);
    va_end(args);
}