#include "kprintf.h"
#include "uart.h"
#include <stdarg.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static void kputc(char c)
{
    #if 0
    uart0_putc_polled(c);    /* always polled — works even during panic */
    #endif

    #if 1
    uart0_putc(c);
    #endif
}

static void kputs(const char *s)
{
    while (*s) kputc(*s++);
}

/* Print an unsigned integer in the given base (10 or 16).
   'upper' controls A-F vs a-f for hex. */
static void kprint_uint(uint32_t val, uint32_t base, int upper)
{
    static const char digits_lower[] = "0123456789abcdef";
    static const char digits_upper[] = "0123456789ABCDEF";
    const char *digits = upper ? digits_upper : digits_lower;

    char buf[12];    /* enough for 32-bit decimal (10 digits) or hex (8 digits) */
    int  i = 0;

    if (val == 0) {
        kputc('0');
        return;
    }

    while (val > 0 && i < (int)sizeof(buf)) {
        buf[i++] = digits[val % base];
        val /= base;
    }

    /* Digits are stored in reverse — print backwards */
    while (i > 0) {
        kputc(buf[--i]);
    }
}

/* ------------------------------------------------------------------ */
/*  kprintf                                                             */
/* ------------------------------------------------------------------ */

void kprintf(const char *fmt, ...) // fmt is format
{
    va_list args;
    va_start(args, fmt);

    while (*fmt) {
        if (*fmt != '%') {
            kputc(*fmt++);
            continue;
        }

        fmt++;    /* skip '%' */

        switch (*fmt++) {
        case 'd': {
            int val = va_arg(args, int);
            if (val < 0) {
                kputc('-');
                kprint_uint((uint32_t)(-(int32_t)val), 10, 0);
            } else {
                kprint_uint((uint32_t)val, 10, 0);
            }
            break;
        }
        case 'u':
            kprint_uint(va_arg(args, uint32_t), 10, 0);
            break;
        case 'x':
            kprint_uint(va_arg(args, uint32_t), 16, 0);
            break;
        case 'X':
            kprint_uint(va_arg(args, uint32_t), 16, 1);
            break;
        case 's':
            kputs(va_arg(args, const char *));
            break;
        case 'c':
            kputc((char)va_arg(args, int));
            break;
        case '%':
            kputc('%');
            break;
        default:
            kputc('?');
            break;
        }
    }

    va_end(args);
}