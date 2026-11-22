# Milestone 1 — UART, SysTick, and Panic
### Week 2 · Step-by-Step Implementation Guide

> **Goal:** By the end of this milestone your firmware will print text over UART,
> count milliseconds with SysTick, and halt with a human-readable panic message
> on any assertion failure.

---

## Prerequisites Checklist

Before starting, confirm:

- [ ] `arm-none-eabi-gcc --version` works in your terminal
- [ ] `qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic` launches (from Milestone 0)
- [ ] Milestone 0 acceptance test (`tests/qemu/test_milestone0.py`) still passes on a clean rebuild

---

## Overview of What You'll Build

```
drivers/
  uart.c        ← UART init, polled TX, ring-buffer interrupt-driven RX/TX
  uart.h
  systick.c     ← SysTick init at 1 kHz, tick counter
  systick.h
lib/
  ringbuf.c     ← Generic power-of-2 lock-free ring buffer
  ringbuf.h
  kprintf.c     ← Bare-metal printf: %d %u %x %s %c (no malloc, no libc)
  kprintf.h
  assert.c      ← ASSERT() macro + panic()
  assert.h
```

`main.c` will be updated to exercise every piece.

---

## Step 1 — Understand the LM3S6965 UART Hardware

> **Read this before writing a single line of code.**

The QEMU `lm3s6965evb` machine exposes UART0 at base address **`0x4000C000`**.

### Key Registers (all 32-bit, word-access only)

| Offset | Name  | Purpose |
|--------|-------|---------|
| `0x000` | `UARTDR`  | Data register — write byte to TX, read byte from RX |
| `0x018` | `UARTFR`  | Flag register — bit 5 = TXFF (TX FIFO full), bit 4 = RXFE (RX FIFO empty) |
| `0x024` | `UARTIBRD` | Integer baud-rate divisor |
| `0x028` | `UARTFBRD` | Fractional baud-rate divisor |
| `0x02C` | `UARTLCRH` | Line control: word length, FIFOs, parity |
| `0x030` | `UARTCTL`  | Control: UART enable, TX enable, RX enable |
| `0x038` | `UARTIFLS` | Interrupt FIFO level select |
| `0x03C` | `UARTIM`   | Interrupt mask (which interrupts are enabled) |
| `0x040` | `UARTRIS`  | Raw interrupt status |
| `0x044` | `UARTMIS`  | Masked interrupt status |
| `0x048` | `UARTICR`  | Interrupt clear register |

### Baud Rate Formula

$$BRD = \frac{f_{sys}}{16 \times baud}$$

QEMU's `lm3s6965evb` runs at **12 MHz** system clock. For **115200 baud**:

$$BRD = \frac{12{,}000{,}000}{16 \times 115{,}200} = 6.510\overline{41}$$

So `UARTIBRD = 6`, `UARTFBRD = round(0.51041 × 64) = 33`.

### Interrupt Number

UART0 is IRQ **5** in the NVIC (interrupt number 5, vector table index 21 = 16 + 5).

---

## Step 2 — Create the File Skeleton

```bash
mkdir -p drivers lib
touch drivers/uart.h drivers/uart.c
touch drivers/systick.h drivers/systick.c
touch lib/ringbuf.h lib/ringbuf.c
touch lib/kprintf.h lib/kprintf.c
touch lib/assert.h lib/assert.c
```

---

## Step 3 — Ring Buffer (`lib/ringbuf.h` / `lib/ringbuf.c`)

The ring buffer is pure C — no hardware, no Cortex-M. Build and test it mentally first.

### `lib/ringbuf.h`

```c
#ifndef RINGBUF_H
#define RINGBUF_H

#include <stdint.h>
#include <stddef.h>

/*
 * Power-of-2 sized byte ring buffer.
 * Capacity must be a power of 2 so the mask trick works.
 * NOT thread-safe by itself — the UART ISR and main code share it,
 * so the caller must disable the relevant interrupt around multi-step ops.
 */
typedef struct {
    uint8_t  *buf;      /* pointer to backing array             */
    uint32_t  mask;     /* capacity - 1  (capacity must be 2^n) */
    volatile uint32_t head;  /* next write index */
    volatile uint32_t tail;  /* next read  index */
} ringbuf_t;

void     rb_init  (ringbuf_t *rb, uint8_t *buf, uint32_t capacity);
int      rb_put   (ringbuf_t *rb, uint8_t byte);   /* 0 = ok, -1 = full  */
int      rb_get   (ringbuf_t *rb, uint8_t *byte);  /* 0 = ok, -1 = empty */
uint32_t rb_count (const ringbuf_t *rb);
int      rb_full  (const ringbuf_t *rb);
int      rb_empty (const ringbuf_t *rb);

#endif /* RINGBUF_H */
```

### `lib/ringbuf.c`

```c
#include "ringbuf.h"

void rb_init(ringbuf_t *rb, uint8_t *buf, uint32_t capacity)
{
    /* capacity must be a power of 2 */
    rb->buf  = buf;
    rb->mask = capacity - 1u;
    rb->head = 0u;
    rb->tail = 0u;
}

int rb_put(ringbuf_t *rb, uint8_t byte)
{
    if (rb_full(rb)) return -1;
    rb->buf[rb->head & rb->mask] = byte;
    rb->head++;          /* intentional unsigned wraparound */
    return 0;
}

int rb_get(ringbuf_t *rb, uint8_t *byte)
{
    if (rb_empty(rb)) return -1;
    *byte = rb->buf[rb->tail & rb->mask];
    rb->tail++;
    return 0;
}

uint32_t rb_count(const ringbuf_t *rb)
{
    return rb->head - rb->tail;   /* wraps correctly with unsigned math */
}

int rb_full(const ringbuf_t *rb)
{
    return rb_count(rb) > rb->mask;
}

int rb_empty(const ringbuf_t *rb)
{
    return rb->head == rb->tail;
}
```

> **Why unsigned wraparound works:** `head` and `tail` are `uint32_t`. When they
> both wrap at `2^32`, `head - tail` still gives the correct count. The mask
> then maps the index into the physical buffer. This avoids a modulo operation.

---

## Step 4 — UART Driver (Polled TX first, then interrupt-driven)

### Strategy: Two Phases

1. **Phase A — Polled TX only** (much simpler). Get characters printing. Verify UART works.
2. **Phase B — Interrupt-driven TX + RX**. Add ring buffers and the ISR. This is what you need for `kprintf` to be non-blocking.

Start Phase A, run on QEMU, then upgrade to Phase B.

---

### `drivers/uart.h`

```c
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
```

---

### `drivers/uart.c` — Phase A (Polled TX only)

Write this version first. It is 40 lines. Do not write the ISR yet.

```c
#include "uart.h"
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Register map                                                        */
/* ------------------------------------------------------------------ */
#define UART0_BASE   0x4000C000UL

#define UART0_DR     (*(volatile uint32_t *)(UART0_BASE + 0x000))
#define UART0_FR     (*(volatile uint32_t *)(UART0_BASE + 0x018))
#define UART0_IBRD   (*(volatile uint32_t *)(UART0_BASE + 0x024))
#define UART0_FBRD   (*(volatile uint32_t *)(UART0_BASE + 0x028))
#define UART0_LCRH   (*(volatile uint32_t *)(UART0_BASE + 0x02C))
#define UART0_CTL    (*(volatile uint32_t *)(UART0_BASE + 0x030))

/* Flag register bits */
#define UARTFR_TXFF  (1u << 5)   /* TX FIFO full  */
#define UARTFR_RXFE  (1u << 4)   /* RX FIFO empty */

/* LCRH bits */
#define UARTLCRH_WLEN_8  (0x3u << 5)  /* 8-bit word length */
#define UARTLCRH_FEN     (1u   << 4)  /* enable FIFOs      */

/* CTL bits */
#define UARTCTL_UARTEN   (1u << 0)
#define UARTCTL_TXE      (1u << 8)
#define UARTCTL_RXE      (1u << 9)

void uart0_init(void)
{
    /* 1. Disable UART during configuration */
    UART0_CTL = 0;

    /* 2. Set baud rate: 12 MHz / (16 * 115200) = 6.510...
          IBRD = 6, FBRD = round(0.510... * 64) = 33 */
    UART0_IBRD = 6;
    UART0_FBRD = 33;

    /* 3. 8-bit, no parity, 1 stop bit, enable FIFOs */
    UART0_LCRH = UARTLCRH_WLEN_8 | UARTLCRH_FEN;

    /* 4. Enable UART, TX, and RX */
    UART0_CTL = UARTCTL_UARTEN | UARTCTL_TXE | UARTCTL_RXE;
}

void uart0_putc_polled(char c)
{
    /* Spin until TX FIFO has space */
    while (UART0_FR & UARTFR_TXFF) { /* busy-wait */ }
    UART0_DR = (uint32_t)c;
}

void uart0_puts_polled(const char *s)
{
    while (*s) {
        uart0_putc_polled(*s++);
    }
}

/* Stubs — will be filled in Phase B */
int  uart0_putc(char c)   { return uart0_putc_polled(c), 0; }
int  uart0_getc(char *c)  { (void)c; return -1; }
void UART0_IRQHandler(void) { }
```

**Stop here. Update `main.c` to call `uart0_init()` then `uart0_puts_polled("Hello UART\n")`. Build, run on QEMU, verify you see the string. Only then continue.**

---

### QEMU Verification (Phase A)

```bash
# Build
cmake --build build

# Run
qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic
```

You should see `Hello UART` appear in the terminal and QEMU exits when `main()` returns (or hangs if you spin in a loop — either is fine for now). Press `Ctrl-A X` to quit QEMU.

---

### `drivers/uart.c` — Phase B (Interrupt-driven TX + RX)

Replace the stubs with the real ISR-based implementation.

Add these includes and buffer declarations near the top of `uart.c`:

```c
#include "uart.h"
#include "../lib/ringbuf.h"
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Additional registers for interrupt-driven operation                 */
/* ------------------------------------------------------------------ */
#define UART0_IFLS   (*(volatile uint32_t *)(UART0_BASE + 0x038))
#define UART0_IMSC   (*(volatile uint32_t *)(UART0_BASE + 0x03C))
#define UART0_MIS    (*(volatile uint32_t *)(UART0_BASE + 0x044))
#define UART0_ICR    (*(volatile uint32_t *)(UART0_BASE + 0x048))

#define UART_IMSC_RXIM  (1u << 4)   /* RX interrupt mask */
#define UART_IMSC_TXIM  (1u << 5)   /* TX interrupt mask */
#define UART_MIS_RXMIS  (1u << 4)
#define UART_MIS_TXMIS  (1u << 5)

/* NVIC registers (Cortex-M3 standard) */
#define NVIC_ISER0   (*(volatile uint32_t *)0xE000E100UL)   /* enable set 0 */
#define UART0_IRQn   5u    /* UART0 is IRQ 5 → bit 5 of ISER0 */

/* ------------------------------------------------------------------ */
/*  Ring buffers: 64 bytes TX, 64 bytes RX                             */
/* ------------------------------------------------------------------ */
static uint8_t   tx_storage[64];
static uint8_t   rx_storage[64];
static ringbuf_t tx_rb;
static ringbuf_t rx_rb;
```

Update `uart0_init()` to enable the NVIC and unmask the RX interrupt:

```c
void uart0_init(void)
{
    UART0_CTL = 0;

    UART0_IBRD = 6;
    UART0_FBRD = 33;
    UART0_LCRH = UARTLCRH_WLEN_8 | UARTLCRH_FEN;

    /* Init ring buffers */
    rb_init(&tx_rb, tx_storage, sizeof(tx_storage));
    rb_init(&rx_rb, rx_storage, sizeof(rx_storage));

    /* Trigger TX interrupt when TX FIFO ≤ 1/8 full (nearly empty),
       trigger RX interrupt when RX FIFO ≥ 1/8 full (even one byte). */
    UART0_IFLS = 0x00;   /* TX trigger: 1/8 full; RX trigger: 1/8 full */

    /* Enable RX interrupt only for now.
       TX interrupt will be enabled when we put something in the TX buffer. */
    UART0_IMSC = UART_IMSC_RXIM;

    UART0_CTL = UARTCTL_UARTEN | UARTCTL_TXE | UARTCTL_RXE;

    /* Enable UART0 IRQ in NVIC */
    NVIC_ISER0 = (1u << UART0_IRQn);
}
```

Add the interrupt-driven `uart0_putc`:

```c
int uart0_putc(char c)
{
    /*
     * Enqueue byte into TX ring buffer.
     * Disable UART TX interrupt around the rb_put to avoid
     * a race where the ISR drains the buffer between our
     * "not full" check and the actual put.
     */
    UART0_IMSC &= ~UART_IMSC_TXIM;      /* mask TX interrupt */
    int rc = rb_put(&tx_rb, (uint8_t)c);
    UART0_IMSC |= UART_IMSC_TXIM;       /* unmask TX interrupt — this will fire */
    return rc;
}

int uart0_getc(char *c)
{
    /*
     * Dequeue byte from RX ring buffer.
     * Disable UART RX interrupt around rb_get to avoid race.
     */
    UART0_IMSC &= ~UART_IMSC_RXIM;
    int rc = rb_get(&rx_rb, (uint8_t *)c);
    UART0_IMSC |= UART_IMSC_RXIM;
    return rc;
}
```

Write the ISR:

```c
void UART0_IRQHandler(void)
{
    uint32_t mis = UART0_MIS;

    /* ---- RX: drain hardware FIFO into rx_rb ---- */
    if (mis & UART_MIS_RXMIS) {
        UART0_ICR = UART_MIS_RXMIS;          /* clear interrupt */
        while (!(UART0_FR & UARTFR_RXFE)) {
            uint8_t byte = (uint8_t)(UART0_DR & 0xFFu);
            rb_put(&rx_rb, byte);             /* drop if full — OK for now */
        }
    }

    /* ---- TX: feed hardware FIFO from tx_rb ---- */
    if (mis & UART_MIS_TXMIS) {
        UART0_ICR = UART_MIS_TXMIS;
        /* Fill TX FIFO until full or buffer empty */
        while (!(UART0_FR & UARTFR_TXFF)) {
            uint8_t byte;
            if (rb_get(&tx_rb, &byte) != 0) {
                /* TX buffer empty: disable TX interrupt so we don't
                   keep firing with nothing to send */
                UART0_IMSC &= ~UART_IMSC_TXIM;
                break;
            }
            UART0_DR = byte;
        }
    }
}
```

> **Important:** The ISR must be wired into the vector table. Open `boot/startup.c`
> and add `UART0_IRQHandler` at vector index 21 (offset 21 in the table, counting
> from the first word which is the initial SP).

#### Wiring the ISR into the Vector Table

In `boot/startup.c`, your vector table currently has weak aliases for core
exceptions. You need to add the peripheral interrupt vectors. The LM3S6965
has 64 IRQs. For now you only need IRQ 5 (UART0) but declare placeholders for
the rest so the linker doesn't leave gaps:

```c
/* Add at the top of startup.c, after the core exception declarations */
extern void UART0_IRQHandler(void);

/* In your vector table array, after the last core exception (IRQ -1 to IRQ -1),
   add the peripheral interrupts starting at index 16 of the array: */

/* Vector table (partial example — extend as needed): */
__attribute__((section(".isr_vector"), used))
static const void *vector_table[] = {
    (void *)0x20010000,         /* 0:  Initial SP                  */
    Reset_Handler,              /* 1:  Reset                       */
    Default_Handler,            /* 2:  NMI                         */
    Default_Handler,            /* 3:  HardFault                   */
    Default_Handler,            /* 4:  MemManage                   */
    Default_Handler,            /* 5:  BusFault                    */
    Default_Handler,            /* 6:  UsageFault                  */
    0, 0, 0, 0,                 /* 7-10: Reserved                  */
    Default_Handler,            /* 11: SVCall                      */
    0, 0,                       /* 12-13: Reserved                 */
    Default_Handler,            /* 14: PendSV                      */
    Default_Handler,            /* 15: SysTick                     */
    /* --- Peripheral IRQs (index 16 = IRQ 0) --- */
    Default_Handler,            /* IRQ 0: GPIO Port A              */
    Default_Handler,            /* IRQ 1: GPIO Port B              */
    Default_Handler,            /* IRQ 2: GPIO Port C              */
    Default_Handler,            /* IRQ 3: GPIO Port D              */
    Default_Handler,            /* IRQ 4: GPIO Port E              */
    UART0_IRQHandler,           /* IRQ 5: UART0  ← this one!      */
    /* Add more Default_Handlers up to IRQ 63 for a complete table */
};
```

> **Note:** Match what you already have in `startup.c` from Milestone 0.
> You are only adding the peripheral IRQ slots after the core exceptions.
> QEMU does not require a complete 64-entry table but it is good practice.

---

## Step 5 — SysTick Driver (`drivers/systick.h` / `drivers/systick.c`)

### Understanding SysTick

SysTick is a Cortex-M standard 24-bit countdown timer built into every Cortex-M core. It lives in the System Control Block:

| Address | Register | Purpose |
|---------|----------|---------|
| `0xE000E010` | `SYST_CSR`   | Control and status (enable, interrupt enable, clock source, COUNTFLAG) |
| `0xE000E014` | `SYST_RVR`   | Reload value (counts down from this to 0) |
| `0xE000E018` | `SYST_CVR`   | Current value (write any value to clear) |

### Calculation for 1 kHz (1 ms period)

QEMU clock: **12 MHz**. For 1 ms period, reload = `12,000,000 / 1000 - 1 = 11,999`.

### `drivers/systick.h`

```c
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
```

### `drivers/systick.c`

```c
#include "systick.h"
#include <stdint.h>

/* SysTick registers */
#define SYST_CSR  (*(volatile uint32_t *)0xE000E010UL)
#define SYST_RVR  (*(volatile uint32_t *)0xE000E014UL)
#define SYST_CVR  (*(volatile uint32_t *)0xE000E018UL)

/* CSR bits */
#define SYST_CSR_ENABLE    (1u << 0)   /* counter enable        */
#define SYST_CSR_TICKINT   (1u << 1)   /* exception on underflow */
#define SYST_CSR_CLKSOURCE (1u << 2)   /* 1 = processor clock   */

/* 12 MHz clock, 1 kHz tick rate → reload = 11999 */
#define SYSTICK_RELOAD 11999UL

/* Global tick counter — volatile because it is written in the ISR
   and read in thread context */
static volatile uint32_t g_tick_count = 0;

void systick_init(void)
{
    SYST_CSR = 0;              /* disable during setup     */
    SYST_RVR = SYSTICK_RELOAD; /* set reload value         */
    SYST_CVR = 0;              /* clear current value      */

    /* Enable counter, enable interrupt, use processor clock */
    SYST_CSR = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
}

uint32_t systick_get_ticks(void)
{
    return g_tick_count;    /* 32-bit read is atomic on Cortex-M */
}

void SysTick_Handler(void)
{
    g_tick_count++;
    /*
     * Future milestone: call sched_tick() here to trigger preemption.
     * For now, just count.
     */
}
```

#### Wire `SysTick_Handler` into the Vector Table

In `boot/startup.c`, replace the `Default_Handler` at vector index 15 (SysTick)
with `SysTick_Handler`. Add `extern void SysTick_Handler(void);` at the top.

---

## Step 6 — `kprintf` (`lib/kprintf.h` / `lib/kprintf.c`)

`kprintf` is a minimal formatted print that calls `uart0_putc_polled` (not the
ISR-driven one — we want it to work reliably even during panic). Support only:
`%d`, `%u`, `%x`, `%s`, `%c`. Nothing else. No malloc. No libc.

### `lib/kprintf.h`

```c
#ifndef KPRINTF_H
#define KPRINTF_H

/* Minimal kernel printf. Supported: %d %u %x %s %c. No malloc, no libc. */
void kprintf(const char *fmt, ...);

#endif /* KPRINTF_H */
```

### `lib/kprintf.c`

```c
#include "kprintf.h"
#include "../drivers/uart.h"
#include <stdarg.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Internal helpers                                                    */
/* ------------------------------------------------------------------ */

static void kputc(char c)
{
    uart0_putc_polled(c);    /* always polled — works even during panic */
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

void kprintf(const char *fmt, ...)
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
```

---

## Step 7 — `panic()` and `ASSERT()` (`lib/assert.h` / `lib/assert.c`)

### `lib/assert.h`

```c
#ifndef ASSERT_H
#define ASSERT_H

/* panic(): print message, file, line, then spin forever.
   Always use polled TX — the interrupt system may be broken. */
void panic(const char *msg, const char *file, int line)
    __attribute__((noreturn));

/* ASSERT macro: evaluates expr; if false, calls panic with location info. */
#define ASSERT(expr) \
    do { \
        if (!(expr)) { \
            panic(#expr, __FILE__, __LINE__); \
        } \
    } while (0)

#endif /* ASSERT_H */
```

### `lib/assert.c`

```c
#include "assert.h"
#include "kprintf.h"

__attribute__((noreturn))
void panic(const char *msg, const char *file, int line)
{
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
    for (;;) { /* deliberate infinite loop */ }
}
```

---

## Step 8 — Update `CMakeLists.txt`

Add the new source files to your build target. Open `CMakeLists.txt` and extend
the `add_executable` (or `target_sources`) call:

```cmake
add_executable(kernel
    main.c
    boot/startup.c
    drivers/uart.c
    drivers/systick.c
    lib/ringbuf.c
    lib/kprintf.c
    lib/assert.c
)

target_include_directories(kernel PRIVATE
    .
    drivers
    lib
    boot
)
```

---

## Step 9 — Update `main.c` (Acceptance Test Demo)

Replace your Milestone 0 `main.c` content with the following. Keep the MPU check
at the top — it already passed and you should leave it as historical context.

```c
#include "drivers/uart.h"
#include "drivers/systick.h"
#include "lib/kprintf.h"
#include "lib/assert.h"

/* Used to verify .data and .bss sections still work correctly */
volatile uint32_t g_test_data = 0xDEADBEEF;
volatile uint32_t g_test_bss;

/* MPU_TYPE register — read to confirm hardware MPU */
#define MPU_TYPE  (*(volatile uint32_t *)0xE000ED90UL)

int main(void)
{
    /* ---- 1. Init hardware ---- */
    uart0_init();
    systick_init();

    /* ---- 2. Banner ---- */
    kprintf("\r\n=== RTOS Kernel — Milestone 1 ===\r\n");
    kprintf("UART: OK (115200 8N1)\r\n");
    kprintf("SysTick: running at 1 kHz\r\n");

    /* ---- 3. Data / BSS section check ---- */
    kprintf("g_test_data = 0x%x (expect 0xdeadbeef)\r\n", g_test_data);
    kprintf("g_test_bss  = 0x%x (expect 0x00000000)\r\n", g_test_bss);
    ASSERT(g_test_data == 0xDEADBEEFU);
    ASSERT(g_test_bss  == 0U);

    /* ---- 4. MPU check (Week 1 confirmation) ---- */
    uint32_t mpu_type = MPU_TYPE;
    kprintf("MPU_TYPE = 0x%x (%u regions)\r\n", mpu_type, (mpu_type >> 8) & 0xFFu);

    /* ---- 5. kprintf format string test ---- */
    kprintf("Formats: d=%d u=%u x=%x s=%s c=%c\r\n",
            -42, 42u, 0xABCDu, "hello", 'K');

    /* ---- 6. SysTick tick counter demo ---- */
    uint32_t t0 = systick_get_ticks();
    /* Busy-wait for ~100 ms (not accurate in QEMU but functional) */
    volatile uint32_t i;
    for (i = 0; i < 500000UL; i++) { /* spin */ }
    uint32_t t1 = systick_get_ticks();
    kprintf("Ticks elapsed during spin: %u\r\n", t1 - t0);
    ASSERT(t1 > t0);    /* ticks must have advanced */

    /* ---- 7. Deliberate ASSERT failure ---- */
    kprintf("About to trigger deliberate ASSERT failure...\r\n");
    ASSERT(1 == 2);     /* This MUST panic */

    /* Should never reach here */
    kprintf("ERROR: execution continued past panic!\r\n");
    for (;;) { }
}
```

---

## Step 10 — Build and Run

```bash
# Configure (only needed once)
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake

# Build
cmake --build build

# Run in QEMU (-nographic routes UART to your terminal)
qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic
```

### Expected Output

```
=== RTOS Kernel — Milestone 1 ===
UART: OK (115200 8N1)
SysTick: running at 1 kHz
g_test_data = 0xdeadbeef (expect 0xdeadbeef)
g_test_bss  = 0x00000000 (expect 0x00000000)
MPU_TYPE = 0x800 (8 regions)
Formats: d=-42 u=42 x=abcd s=hello c=K
Ticks elapsed during spin: <some non-zero number>

*** PANIC ***
  Message : 1 == 2
  File    : main.c
  Line    : <line number>
Halting.
```

Press `Ctrl-A X` to quit QEMU after the panic output appears.

---

## Step 11 — Write the Automated Test (`tests/qemu/test_milestone1.py`)

Create the test script that will run as part of your CI pipeline. Mirror the
structure of `test_milestone0.py` from Milestone 0.

```python
#!/usr/bin/env python3
"""
Milestone 1 Acceptance Test
Launches QEMU, captures UART output, checks expected strings, then quits.
"""

import subprocess
import sys
import time

QEMU_CMD = [
    "qemu-system-arm",
    "-machine", "lm3s6965evb",
    "-kernel",  "build/kernel.elf",
    "-nographic",
    "-semihosting-config", "enable=on",
]

REQUIRED_STRINGS = [
    "Milestone 1",
    "UART: OK",
    "SysTick: running at 1 kHz",
    "g_test_data = 0xdeadbeef",
    "g_test_bss  = 0x00000000",
    "MPU_TYPE = 0x800",
    "d=-42 u=42 x=abcd s=hello c=K",
    "Ticks elapsed during spin:",
    "*** PANIC ***",
    "Message : 1 == 2",
    "Halting.",
]

def main():
    proc = subprocess.Popen(
        QEMU_CMD,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )

    output_lines = []
    deadline = time.time() + 15.0   # 15-second timeout

    try:
        while time.time() < deadline:
            line = proc.stdout.readline()
            if not line:
                break
            line = line.rstrip()
            print(f"[QEMU] {line}")
            output_lines.append(line)
            if "Halting." in line:
                break   # panic reached — test complete
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()

    full_output = "\n".join(output_lines)

    failed = []
    for expected in REQUIRED_STRINGS:
        if expected not in full_output:
            failed.append(expected)

    if failed:
        print("\n[FAIL] Missing expected strings:")
        for s in failed:
            print(f"  - {s!r}")
        sys.exit(1)
    else:
        print("\n[PASS] All Milestone 1 acceptance checks passed.")
        sys.exit(0)

if __name__ == "__main__":
    main()
```

Run with:

```bash
python tests/qemu/test_milestone1.py
```

---

## Step 12 — Debug Tips

### UART produces no output

1. Check that `uart0_init()` is called **before** any `kprintf`.
2. Add a `uart0_puts_polled("RAW TEST\n")` right after `uart0_init()` to rule out the ring buffer path.
3. Inspect registers in GDB: `x/4wx 0x4000C030` should show the CTL register with UART enabled.

### SysTick ticks never advance

1. Confirm `SysTick_Handler` is in the vector table at index 15 (not `Default_Handler`).
2. In GDB, break at `SysTick_Handler` and verify it hits: `b SysTick_Handler`.
3. Read `0xE000E010` in GDB (`x/wx 0xE000E010`) — bits 0 and 1 should be set.
4. Read `0xE000E014` — should be `0x00002EDF` (11999 = `0x2EDF`).

### panic() not halting (execution continues)

Ensure `for (;;) {}` is truly inside `panic()` and the compiler has not optimized
it away. With `-O0` (from your Milestone 0 build flags) this should not happen.
The `__attribute__((noreturn))` both marks intent and suppresses the warning that
`panic()` has no return value.

### Interrupt-driven TX: no output at all

The TX interrupt fires when the TX FIFO drops below the threshold. QEMU may not
fire the TXIM interrupt immediately on `uart0_init()`. The sequence is:
1. `uart0_putc()` puts byte in `tx_rb` and enables `UART_IMSC_TXIM`.
2. UART TX FIFO becomes empty → fires TXMIS.
3. ISR drains `tx_rb` into the hardware FIFO.
4. When `tx_rb` is empty, ISR clears `UART_IMSC_TXIM` to suppress further firing.

If you are stuck, verify with Phase A (polled TX) first. `kprintf` calls
`uart0_putc_polled` which is always polled, so it should work regardless of
whether the ISR is set up correctly.

---

## Acceptance Criteria Checklist

Before calling Milestone 1 complete, every item below must be true:

- [ ] `cmake --build build` succeeds with zero warnings (you have `-Wall -Wextra -Werror`)
- [ ] `qemu-system-arm ... -nographic` shows the full expected output
- [ ] Ticks counter shows a **non-zero** value after the spin loop
- [ ] Deliberate `ASSERT(1 == 2)` prints the panic message with correct file and line number
- [ ] `python tests/qemu/test_milestone1.py` exits with code 0
- [ ] No `arm-none-eabi-size` regression: check that BSS/data/text sizes are reasonable
- [ ] Git commit with message like `milestone1: UART, SysTick, kprintf, panic`

---

## Key Concepts to Understand (Before Moving On)

Answer these questions in your own words — if you cannot, re-read the relevant section:

1. **Why `volatile` on `g_tick_count` in `systick.c`?** What goes wrong without it?
2. **Why does `kprintf` call `uart0_putc_polled` and not `uart0_putc`?** Under what conditions would the interrupt-driven path fail?
3. **What does the `mask` trick (`head & mask`) accomplish in the ring buffer?** Why must the capacity be a power of 2?
4. **What would happen if the TX interrupt fired while `uart0_putc` was halfway through `rb_put`?** This is the race the `IMSC` masking prevents.
5. **What is the relationship between `SYST_RVR` and the tick period?** Derive the formula yourself.
6. **Why is `__attribute__((noreturn))` on `panic()` useful beyond documentation?**

---

## What's Next: Milestone 2 Preview

Milestone 2 adds tasks and the context switch — the heart of the RTOS. You will:
- Define the Task Control Block (TCB) struct
- Write the first context switch in ARM assembly (save R4–R11 on PSP, switch stacks)
- Launch the first task via SVC
- Trigger preemption from the SysTick ISR you built today

The SysTick handler you wrote in this milestone — currently just `g_tick_count++` —
will gain a call to `sched_tick()` that pends PendSV to trigger a context switch.
Keep the handler short and clean.
