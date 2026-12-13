# Milestone 5 — Robustness and Fault Handling
### Week 6 · Step-by-Step Implementation Guide

> **Goal:** By the end of this milestone your RTOS will be a **self-diagnosing
> kernel** with stack-canary overflow detection on every context switch, a
> stack high-water-mark API, an assembly fault trampoline that separates `MSP`
> vs `PSP` exception frames via `EXC_RETURN` bit 2, separate `MemManage`,
> `BusFault`, `UsageFault`, and `HardFault` handlers decoding `CFSR`/`HFSR`/
> `MMFAR`/`BFAR`, `CCR` traps for divide-by-zero and unaligned access, and a
> deliberate fault suite verified with `arm-none-eabi-addr2line`.

---

## Prerequisites Checklist

Before starting, confirm:

- [ ] `cmake --build build` compiles cleanly with zero warnings under `-Wall -Wextra -Werror`
- [ ] Milestone 4 passes in QEMU (`=== MILESTONE 4 ALL DEMOS COMPLETE ===`) and host tests pass in `build_host`
- [ ] You understand how `PendSV_Handler` in [`arch/cortex-m/context_switch.S`](file:///c:/git/Qemu_RTOS/arch/cortex-m/context_switch.S) saves `R4–R11` on `PSP` and calls `sched_pick_next()`
- [ ] You know what weak exception aliases exist in [`boot/startup.c`](file:///c:/git/Qemu_RTOS/boot/startup.c) (`HardFault_Handler`, `MemManage_Handler`, `BusFault_Handler`, `UsageFault_Handler`)

---

## Overview of What You'll Build

```
lib/
  kprintf.h / .c         ← MODIFY:  add kprintf_polled() + zero-padded hex (%08x)
  assert.c               ← MODIFY:  use kprintf_polled() inside panic()
kernel/
  task.h / .c            ← MODIFY:  stack painting, canary check, task_stack_high_water_mark()
  sched.c                ← MODIFY:  check g_current_task canary in sched_pick_next()
arch/cortex-m/
  fault_asm.S            ← NEW:     HardFault/MemManage/BusFault/UsageFault assembly trampolines
  fault.h / .c           ← NEW:     fault_init(), optional MPU guards, CFSR/HFSR/MMFAR/BFAR decoder
CMakeLists.txt           ← MODIFY:  add arch/cortex-m/fault.c and arch/cortex-m/fault_asm.S
main.c                   ← REWRITE: interactive / selectable fault tests + canary & HWM check
tests/host/
  stubs/kprintf.h        ← MODIFY:  declare kprintf_polled() stub
  test_stubs.c           ← MODIFY:  implement kprintf_polled() stub
  test_main.c            ← MODIFY:  add host tests for stack high-water-mark and canary detection
```

---

## Conceptual Map — Read This First

### 1. Stack Layout, Painting, and Canaries

On ARM Cortex-M, stacks grow **downward** (from high addresses toward low addresses). In `task_create()`, the caller passes `uint32_t *stack` (lowest address = `stack_base`) and `stack_size` in bytes:

```
High address (stack + stack_words)
  ┌─────────────────────────────────┐
  │ Hardware frame (xPSR..R0)       │  8 words (32 bytes)
  │ Software frame (R11..R4)        │  8 words (32 bytes)
  ├─────────────────────────────────┤  ◄── initial tcb->sp
  │                                 │
  │ Painted with 0xA5A5A5A5         │  ◄── untouched free space
  │ (measured for high-water mark)  │      stack grows DOWN into here
  │                                 │
  ├─────────────────────────────────┤
  │ Canary word(s): 0xDEADC0DE      │  ◄── stack_base[0 .. STACK_CANARY_WORDS-1]
  └─────────────────────────────────┘
Low address (stack_base)
```

- **Stack High-Water Mark:** By painting the stack with `0xA5A5A5A5` at creation time and walking upward from `stack_base + STACK_CANARY_WORDS` until the first non-`0xA5A5A5A5` word, you know the **exact peak stack consumption** in bytes.
- **Canary Check:** Placing `0xDEADC0DE` at `stack_base[0..1]` and checking both the canary words **and** `(uintptr_t)tcb->sp >= (uintptr_t)(tcb->stack_base + STACK_CANARY_WORDS)` at the start of `sched_pick_next()` catches stack overflows on every context switch.

---

### 2. Why Fault Handlers & `panic()` MUST Use Polled UART TX

Look closely at [`lib/kprintf.c`](file:///c:/git/Qemu_RTOS/lib/kprintf.c) and [`drivers/uart.c`](file:///c:/git/Qemu_RTOS/drivers/uart.c):
- Normal `kprintf()` calls `uart0_putc()`, which pushes bytes into a **64-byte TX ring buffer** drained asynchronously by `UART0_IRQHandler`.
- Inside `HardFault_Handler` (priority `-1`), `MemManage`/`BusFault`/`UsageFault` (priority `0`), or `PendSV_Handler` (where `CPSID I` sets `PRIMASK = 1`), **`UART0_IRQHandler` cannot preempt to drain the ring buffer!**
- A fault dump is ~500 bytes. If you call normal `kprintf()`, the first 64 bytes fill `tx_rb` and the remaining ~440 bytes are **silently dropped**.

**Fix:** Add `kprintf_polled()` using `uart0_putc_polled()`, and use it in both `panic()` and `fault_handler()`.

---

### 3. Hardware Exception Frame & `EXC_RETURN` Bit 2

When any Cortex-M3 exception occurs, hardware automatically pushes 8 registers onto whichever stack was active (**MSP** or **PSP**):

```
Low address (SP after exception entry)
  [0] R0
  [1] R1
  [2] R2
  [3] R3
  [4] R12
  [5] LR   ← return address of the function that called the faulting code
  [6] PC   ← exact faulting instruction address (feed this to addr2line!)
  [7] xPSR
High address
```

Simultaneously, the CPU loads `LR` with a special **`EXC_RETURN`** value:

| `EXC_RETURN` | Meaning | Stack Used | Bit 2 (`LR & 0x4`) |
|---|---|---|---|
| `0xFFFFFFF1` | Return to Handler mode | MSP | `0` |
| `0xFFFFFFF9` | Return to Thread mode | MSP | `0` |
| `0xFFFFFFFD` | Return to Thread mode (RTOS tasks!) | PSP | **`1`** |

So in assembly, testing bit 2 of `LR` (`TST LR, #4`) tells you **unambiguously** whether the stacked frame lives at `MSP` or `PSP`:

```asm
TST     LR, #4
ITE     EQ
MRSEQ   R0, MSP
MRSNE   R0, PSP
```

---

### 4. Fault Escalation & System Control Block (SCB) Registers

By default on reset, `MemManage`, `BusFault`, and `UsageFault` are **disabled** in `SCB->SHCSR` — any fault escalates directly to `HardFault` (`HFSR.FORCED = 1`). Enabling them separately in `SHCSR` routes each fault to its dedicated handler:

| Register | Address | Purpose |
|---|---|---|
| `SCB->CCR` | `0xE000ED14` | Enable `UNALIGN_TRP` (bit 3) and `DIV_0_TRP` (bit 4) |
| `SCB->SHCSR` | `0xE000ED24` | Enable `MEMFAULTENA` (bit 16), `BUSFAULTENA` (bit 17), `USGFAULTENA` (bit 18) |
| `SCB->CFSR` | `0xE000ED28` | Packed fault status: `MMFSR` `[7:0]`, `BFSR` `[15:8]`, `UFSR` `[31:16]` |
| `SCB->HFSR` | `0xE000ED2C` | HardFault status: `VECTTBL` (bit 1), `FORCED` (bit 30), `DEBUGEVT` (bit 31) |
| `SCB->MMFAR` | `0xE000ED34` | MemManage faulting address (valid **only** if `CFSR.MMARVALID` bit 7 == 1) |
| `SCB->BFAR` | `0xE000ED38` | BusFault faulting address (valid **only** if `CFSR.BFARVALID` bit 15 == 1) |

---

### 5. Two Crucial Cortex-M3 Memory Map Gotchas (`lm3s6965evb`)

Before writing the deliberate fault tests, understand these two architectural facts about ARMv7-M without an MPU:

1. **Address `0x00000000` is Flash, NOT an unmapped page!**
   Reading `*(volatile uint32_t *)0x00000000` reads word 0 of the vector table (`_estack = 0x20010000`) and **will not fault** unless an MPU guard region blocks `0x00000000`.
2. **SRAM (`0x20000000`) is executable in the default memory map!**
   Jumping to a buffer in SRAM (`0x2000xxxx | 1`) **succeeds** unless the MPU marks SRAM as **Execute-Never (`XN = 1`)** (or you jump to a Peripheral/System `XN` address like `0x40000001`).

Because Milestone 0 already proved `MPU_TYPE == 0x00000800` (8 hardware regions available), Milestone 5 can enable **2 minimal MPU guard regions** with `PRIVDEFENA = 1` (keeping the default memory map for everything else until Milestone 6 adds full per-partition MPU regions):
- **Region 0:** `0x00000000`, 32 bytes, `AP = 0b000` (No Access), `XN = 1` → catches **null-pointer dereferences** (`MemManage: DACCVIOL, MMFAR = 0x00000000`)!
- **Region 1:** `0x20000000`, 64 KB SRAM, `AP = 0b011` (Full RW), **`XN = 1`** → catches **execute-from-data** in SRAM (`MemManage: IACCVIOL`)!

---

## Step 1 — Add `kprintf_polled()` and `%08x` Padding (`lib/`)

### 1.1 — Update `lib/kprintf.h`

Add `kprintf_polled()`:

```c
#ifndef KPRINTF_H
#define KPRINTF_H

/* Minimal kernel printf. Supported: %d %u %x %X %08x %s %c %%. No malloc, no libc. */
void kprintf(const char *fmt, ...);

/* Polled variant — safe inside fault handlers, panic(), and PRIMASK=1 sections. */
void kprintf_polled(const char *fmt, ...);

#endif /* KPRINTF_H */
```

### 1.2 — Update `lib/kprintf.c`

Refactor `kprintf.c` around a shared `kvprintf(void (*putc_fn)(char), const char *fmt, va_list args)` helper so formatting logic is never duplicated, and add `'0'`-padding + width parsing so `%08x` prints full 32-bit addresses (`0x00001a3c`):

```c
#include "kprintf.h"
#include "uart.h"
#include <stdarg.h>
#include <stdint.h>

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

static void kprint_uint(void (*putc_fn)(char), uint32_t val, uint32_t base,
                        int upper, int width, char pad) {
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
```

### 1.3 — Update `lib/assert.c`

Switch `panic()` to `kprintf_polled()` and disable interrupts once printed so the system halts cleanly in `wfi`:

```c
#include "assert.h"
#include "kprintf.h"

__attribute__((noreturn)) void panic(const char *msg, const char *file, int line) {
    /* Polled TX works even when interrupts are masked (e.g., PendSV or faults). */
    kprintf_polled("\r\n*** PANIC ***\r\n");
    kprintf_polled("  Message : %s\r\n", msg);
    kprintf_polled("  File    : %s\r\n", file);
    kprintf_polled("  Line    : %d\r\n", line);
    kprintf_polled("Halting.\r\n");

    __asm volatile("cpsid i" ::: "memory");
    for (;;) {
        __asm volatile("wfi");
    }
}
```

> [!NOTE]
> `lib/assert.c` is only compiled into the ARM `kernel.elf` target (`tests/host/` provides its own `panic()` in `test_stubs.c`), so `__asm volatile("cpsid i")` stays out of host builds.

---

## Step 2 — Stack Canary & High-Water-Mark API (`kernel/task.h`, `task.c`, `sched.c`)

### 2.1 — Update `kernel/task.h`

Add the canary constants and function declarations to [`kernel/task.h`](file:///c:/git/Qemu_RTOS/kernel/task.h):

```c
/* Stack robustness constants */
#define STACK_CANARY_MAGIC 0xDEADC0DEu
#define STACK_PAINT_WORD   0xA5A5A5A5u
#define STACK_CANARY_WORDS 2u /* 8 bytes at stack_base[0..1] */
```

And declare the new APIs near the bottom of `kernel/task.h`:

```c
/* Check stack canary words and SP lower bound for 'tcb'. Calls panic() on overflow. */
void task_check_stack_canary(const tcb_t *tcb);

/* Return peak stack usage in bytes (excluding reserved canary words). */
uint32_t task_stack_high_water_mark(const tcb_t *tcb);
```

### 2.2 — Update `kernel/task.c`

In [`kernel/task.c`](file:///c:/git/Qemu_RTOS/kernel/task.c), update `task_create()` to paint the stack and plant the canary **before** pushing the initial exception frame, and implement the two functions:

```c
void task_create(tcb_t *tcb, void (*entry)(void *arg), void *arg, uint32_t *stack, uint32_t stack_size,
                 uint8_t priority, uint8_t time_slice, const char *name) {
    ASSERT(priority < NUM_PRIORITIES);
    ASSERT(stack != NULL);

    uint32_t stack_words = stack_size / sizeof(uint32_t);
    /* Must hold at least the canary guard + 16-word initial context frame */
    ASSERT(stack_words >= (16u + STACK_CANARY_WORDS));

    /* 1. Paint entire stack for high-water-mark measurement */
    for (uint32_t i = 0u; i < stack_words; i++) {
        stack[i] = STACK_PAINT_WORD;
    }

    /* 2. Plant stack canary at the bottom (lowest addresses) */
    for (uint32_t i = 0u; i < STACK_CANARY_WORDS; i++) {
        stack[i] = STACK_CANARY_MAGIC;
    }

    uint32_t *top = stack + stack_words;

    /* Cortex-M ABI requires 8-byte stack alignment */
    top = (uint32_t *)((uintptr_t)top & ~(uintptr_t)0x7u);

    /* ... existing auto-stacked & software-saved frame pushes unchanged ... */
```

Then add `task_check_stack_canary()` and `task_stack_high_water_mark()` at the bottom of `kernel/task.c`:

```c
void task_check_stack_canary(const tcb_t *tcb) {
    if (tcb == NULL || tcb->stack_base == NULL) {
        return;
    }

    for (uint32_t i = 0u; i < STACK_CANARY_WORDS; i++) {
        if (tcb->stack_base[i] != STACK_CANARY_MAGIC) {
            kprintf_polled("\r\n[STACK OVERFLOW] Task='%s' canary[%u] corrupted! "
                           "expected=0x%08X actual=0x%08X sp=0x%08X base=0x%08X\r\n",
                           tcb->name ? tcb->name : "?",
                           i,
                           STACK_CANARY_MAGIC,
                           tcb->stack_base[i],
                           (uint32_t)(uintptr_t)tcb->sp,
                           (uint32_t)(uintptr_t)tcb->stack_base);
            panic("Stack canary corrupted", __FILE__, __LINE__);
        }
    }

    if ((uintptr_t)tcb->sp < (uintptr_t)(tcb->stack_base + STACK_CANARY_WORDS)) {
        kprintf_polled("\r\n[STACK OVERFLOW] Task='%s' SP below guard! "
                       "sp=0x%08X min=0x%08X\r\n",
                       tcb->name ? tcb->name : "?",
                       (uint32_t)(uintptr_t)tcb->sp,
                       (uint32_t)(uintptr_t)(tcb->stack_base + STACK_CANARY_WORDS));
        panic("Stack pointer overflow", __FILE__, __LINE__);
    }
}

uint32_t task_stack_high_water_mark(const tcb_t *tcb) {
    if (tcb == NULL || tcb->stack_base == NULL) {
        return 0u;
    }

    uint32_t total_words = tcb->stack_size / sizeof(uint32_t);
    if (total_words <= STACK_CANARY_WORDS) {
        return tcb->stack_size;
    }

    uint32_t idx = STACK_CANARY_WORDS;
    while (idx < total_words && tcb->stack_base[idx] == STACK_PAINT_WORD) {
        idx++;
    }

    /* Words from stack_base[STACK_CANARY_WORDS] up to idx-1 were never touched */
    uint32_t untouched_words = idx - STACK_CANARY_WORDS;
    uint32_t usable_words    = total_words - STACK_CANARY_WORDS;
    uint32_t peak_used_words = usable_words - untouched_words;

    return peak_used_words * (uint32_t)sizeof(uint32_t);
}
```

### 2.3 — Check Canary on Every Context Switch (`kernel/sched.c`)

In [`kernel/sched.c`](file:///c:/git/Qemu_RTOS/kernel/sched.c), at the very top of `sched_pick_next()`:

```c
tcb_t *sched_pick_next(void) {
    /* 0. Verify the outgoing task did not overflow its stack before switching away */
    if (g_current_task != NULL) {
        task_check_stack_canary(g_current_task);
    }

    /* 1. Mark the outgoing task as READY (unless it was delayed/blocked) ... */
```

> [!TIP]
> Because `PendSV_Handler` stores the outgoing task's updated `PSP` into `g_current_task->sp` **before** calling `BL sched_pick_next`, both `tcb->sp` and `tcb->stack_base[]` are up to date at that exact point — and because `task_check_stack_canary()` is pure C in `kernel/task.c`, it runs in host tests too!

---

## Step 3 — Assembly Fault Trampolines (`arch/cortex-m/fault_asm.S`)

Create `arch/cortex-m/fault_asm.S`. Each of the four fault vector names matches the weak aliases already in [`boot/startup.c`](file:///c:/git/Qemu_RTOS/boot/startup.c), so the linker overrides them automatically.

```asm
/* fault_asm.S — Cortex-M3 fault exception trampolines
 *
 * Determines whether the stacked exception frame [R0-R3, R12, LR, PC, xPSR]
 * was pushed onto MSP (EXC_RETURN bit 2 == 0) or PSP (EXC_RETURN bit 2 == 1),
 * and tail-calls fault_handler(frame, exc_return, fault_type).
 */

    .syntax unified
    .thumb
    .text

    .extern fault_handler

    .global HardFault_Handler
    .type   HardFault_Handler, %function
HardFault_Handler:
    MOVS    R2, #0              /* fault_type = 0 (HardFault) */
    B       fault_common
    .size   HardFault_Handler, . - HardFault_Handler

    .global MemManage_Handler
    .type   MemManage_Handler, %function
MemManage_Handler:
    MOVS    R2, #1              /* fault_type = 1 (MemManage) */
    B       fault_common
    .size   MemManage_Handler, . - MemManage_Handler

    .global BusFault_Handler
    .type   BusFault_Handler, %function
BusFault_Handler:
    MOVS    R2, #2              /* fault_type = 2 (BusFault) */
    B       fault_common
    .size   BusFault_Handler, . - BusFault_Handler

    .global UsageFault_Handler
    .type   UsageFault_Handler, %function
UsageFault_Handler:
    MOVS    R2, #3              /* fault_type = 3 (UsageFault) */
    B       fault_common
    .size   UsageFault_Handler, . - UsageFault_Handler

    .type   fault_common, %function
fault_common:
    TST     LR, #4              /* Bit 2 of EXC_RETURN: 0 = MSP, 1 = PSP */
    ITE     EQ
    MRSEQ   R0, MSP             /* arg0: stacked frame pointer (MSP)     */
    MRSNE   R0, PSP             /* arg0: stacked frame pointer (PSP)     */
    MOV     R1, LR              /* arg1: EXC_RETURN value                */
    B       fault_handler     /* tail-call C decoder (never returns)   */
    .size   fault_common, . - fault_common
```

> [!IMPORTANT]
> **Do not omit `.type <Handler>, %function`!** Without `%function`, the ELF symbol lacks the Thumb bit (bit 0 = 1) in `g_vector_table[]`, causing an immediate `INVSTATE` lockup the moment the CPU tries to enter the fault handler.

---

## Step 4 — Fault Configuration, MPU Guards & C Decoder (`arch/cortex-m/fault.h` & `fault.c`)

### 4.1 — Create `arch/cortex-m/fault.h`

```c
#ifndef FAULT_H
#define FAULT_H

#include <stdint.h>

/* Hardware-stacked exception frame layout (ARMv7-M, low -> high address) */
typedef struct {
    uint32_t r0;
    uint32_t r1;
    uint32_t r2;
    uint32_t r3;
    uint32_t r12;
    uint32_t lr;
    uint32_t pc;
    uint32_t xpsr;
} fault_stack_frame_t;

/*
 * Enable separate MemManage, BusFault, and UsageFault handlers in SCB->SHCSR,
 * and enable divide-by-zero + unaligned access traps in SCB->CCR.
 */
void fault_init(void);

/*
 * Enable minimal 2-region MPU guards with PRIVDEFENA=1:
 *   Region 0: 0x00000000 (32 B, No Access, XN) -> catches NULL dereferences
 *   Region 1: 0x20000000 (64 KB, RW, XN)       -> catches execute-from-SRAM-data
 */
void fault_enable_mpu_guards(void);

/* C fault decoder invoked from fault_asm.S (never returns). */
void fault_handler(const fault_stack_frame_t *frame, uint32_t exc_return, uint32_t fault_type)
    __attribute__((noreturn));

#endif /* FAULT_H */
```

### 4.2 — Create `arch/cortex-m/fault.c`

Implement `fault_init()`, `fault_enable_mpu_guards()`, and `fault_handler()` decoding every bit of `CFSR` (`MMFSR`, `BFSR`, `UFSR`), `HFSR`, `MMFAR`, and `BFAR`:

```c
#include "fault.h"
#include "kprintf.h"
#include "task.h"
#include <stddef.h>
#include <stdint.h>

/* ================================================================== */
/*  ARMv7-M System Control Block (SCB) & MPU Registers                */
/* ================================================================== */
#define SCB_CCR    (*((volatile uint32_t *)0xE000ED14u))
#define SCB_SHCSR  (*((volatile uint32_t *)0xE000ED24u))
#define SCB_CFSR   (*((volatile uint32_t *)0xE000ED28u))
#define SCB_HFSR   (*((volatile uint32_t *)0xE000ED2Cu))
#define SCB_MMFAR  (*((volatile uint32_t *)0xE000ED34u))
#define SCB_BFAR   (*((volatile uint32_t *)0xE000ED38u))

/* SCB->CCR bits */
#define CCR_UNALIGN_TRP (1u << 3)
#define CCR_DIV_0_TRP   (1u << 4)

/* SCB->SHCSR bits */
#define SHCSR_MEMFAULTENA (1u << 16)
#define SHCSR_BUSFAULTENA (1u << 17)
#define SHCSR_USGFAULTENA (1u << 18)

/* SCB->CFSR bit masks: MMFSR [7:0], BFSR [15:8], UFSR [31:16] */
#define CFSR_IACCVIOL    (1u << 0)
#define CFSR_DACCVIOL    (1u << 1)
#define CFSR_MUNSTKERR   (1u << 3)
#define CFSR_MSTKERR     (1u << 4)
#define CFSR_MMARVALID   (1u << 7)

#define CFSR_IBUSERR     (1u << 8)
#define CFSR_PRECISERR   (1u << 9)
#define CFSR_IMPRECISERR (1u << 10)
#define CFSR_UNSTKERR    (1u << 11)
#define CFSR_STKERR      (1u << 12)
#define CFSR_BFARVALID   (1u << 15)

#define CFSR_UNDEFINSTR  (1u << 16)
#define CFSR_INVSTATE    (1u << 17)
#define CFSR_INVPC       (1u << 18)
#define CFSR_NOCP        (1u << 19)
#define CFSR_UNALIGNED   (1u << 24)
#define CFSR_DIVBYZERO   (1u << 25)

/* SCB->HFSR bits */
#define HFSR_VECTTBL     (1u << 1)
#define HFSR_FORCED      (1u << 30)
#define HFSR_DEBUGEVT    (1u << 31)

/* MPU registers (PMSAv7) */
#define MPU_TYPE (*((volatile uint32_t *)0xE000ED90u))
#define MPU_CTRL (*((volatile uint32_t *)0xE000ED94u))
#define MPU_RNR  (*((volatile uint32_t *)0xE000ED98u))
#define MPU_RBAR (*((volatile uint32_t *)0xE000ED9Cu))
#define MPU_RASR (*((volatile uint32_t *)0xE000EDA0u))

#define MPU_CTRL_ENABLE     (1u << 0)
#define MPU_CTRL_PRIVDEFENA (1u << 2)

#define MPU_RASR_ENABLE     (1u << 0)
#define MPU_RASR_SIZE(n)    (((uint32_t)(n) & 0x1Fu) << 1) /* size = 2^(n+1) bytes */
#define MPU_RASR_C          (1u << 17)
#define MPU_RASR_AP_NO      (0u << 24)
#define MPU_RASR_AP_RW      (3u << 24)
#define MPU_RASR_XN         (1u << 28)

void fault_init(void) {
    /* Enable MemManage, BusFault, and UsageFault separately */
    SCB_SHCSR |= SHCSR_MEMFAULTENA | SHCSR_BUSFAULTENA | SHCSR_USGFAULTENA;

    /* Trap unaligned word/halfword accesses and integer divide-by-zero */
    SCB_CCR |= CCR_UNALIGN_TRP | CCR_DIV_0_TRP;

    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

void fault_enable_mpu_guards(void) {
    if (MPU_TYPE == 0u) {
        return;
    }

    MPU_CTRL = 0u; /* Disable while configuring */

    /* Region 0: Null page guard 0x00000000..0x0000001F (32 bytes, No Access, XN) */
    MPU_RNR  = 0u;
    MPU_RBAR = 0x00000000u;
    MPU_RASR = MPU_RASR_XN | MPU_RASR_AP_NO | MPU_RASR_SIZE(4u) | MPU_RASR_ENABLE;

    /* Region 1: SRAM 0x20000000..0x2000FFFF (64 KB, Full RW, Execute-Never) */
    MPU_RNR  = 1u;
    MPU_RBAR = 0x20000000u;
    MPU_RASR = MPU_RASR_XN | MPU_RASR_AP_RW | MPU_RASR_C | MPU_RASR_SIZE(15u) | MPU_RASR_ENABLE;

    /* Enable MPU + default background map for privileged accesses outside regions */
    MPU_CTRL = MPU_CTRL_ENABLE | MPU_CTRL_PRIVDEFENA;
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

static const char *fault_type_name(uint32_t fault_type) {
    switch (fault_type) {
    case 0u: return "HardFault";
    case 1u: return "MemManage";
    case 2u: return "BusFault";
    case 3u: return "UsageFault";
    default: return "UnknownFault";
    }
}

static void decode_cfsr(uint32_t cfsr) {
    kprintf_polled("  CFSR Flags:\r\n");
    if (cfsr == 0u) {
        kprintf_polled("    (none)\r\n");
        return;
    }

    /* MMFSR [7:0] */
    if (cfsr & CFSR_IACCVIOL)    kprintf_polled("    [MMFSR] IACCVIOL   : Instruction access violation (XN / MPU)\r\n");
    if (cfsr & CFSR_DACCVIOL)    kprintf_polled("    [MMFSR] DACCVIOL   : Data access violation\r\n");
    if (cfsr & CFSR_MUNSTKERR)   kprintf_polled("    [MMFSR] MUNSTKERR  : MemManage fault on exception unstacking\r\n");
    if (cfsr & CFSR_MSTKERR)     kprintf_polled("    [MMFSR] MSTKERR    : MemManage fault on exception stacking\r\n");
    if (cfsr & CFSR_MMARVALID)   kprintf_polled("    [MMFSR] MMARVALID  : MMFAR holds valid fault address\r\n");

    /* BFSR [15:8] */
    if (cfsr & CFSR_IBUSERR)     kprintf_polled("    [BFSR]  IBUSERR    : Instruction bus error\r\n");
    if (cfsr & CFSR_PRECISERR)   kprintf_polled("    [BFSR]  PRECISERR  : Precise data bus error\r\n");
    if (cfsr & CFSR_IMPRECISERR) kprintf_polled("    [BFSR]  IMPRECISERR: Imprecise data bus error\r\n");
    if (cfsr & CFSR_UNSTKERR)    kprintf_polled("    [BFSR]  UNSTKERR   : BusFault on exception unstacking\r\n");
    if (cfsr & CFSR_STKERR)      kprintf_polled("    [BFSR]  STKERR     : BusFault on exception stacking\r\n");
    if (cfsr & CFSR_BFARVALID)   kprintf_polled("    [BFSR]  BFARVALID  : BFAR holds valid fault address\r\n");

    /* UFSR [31:16] */
    if (cfsr & CFSR_UNDEFINSTR)  kprintf_polled("    [UFSR]  UNDEFINSTR : Undefined instruction\r\n");
    if (cfsr & CFSR_INVSTATE)    kprintf_polled("    [UFSR]  INVSTATE   : Invalid EPSR state (e.g. Thumb bit = 0)\r\n");
    if (cfsr & CFSR_INVPC)       kprintf_polled("    [UFSR]  INVPC      : Invalid EXC_RETURN load to PC\r\n");
    if (cfsr & CFSR_NOCP)        kprintf_polled("    [UFSR]  NOCP       : Coprocessor access attempted\r\n");
    if (cfsr & CFSR_UNALIGNED)   kprintf_polled("    [UFSR]  UNALIGNED  : Unaligned memory access\r\n");
    if (cfsr & CFSR_DIVBYZERO)   kprintf_polled("    [UFSR]  DIVBYZERO  : Integer divide by zero\r\n");
}

static void decode_hfsr(uint32_t hfsr) {
    kprintf_polled("  HFSR Flags:\r\n");
    if (hfsr == 0u) {
        kprintf_polled("    (none)\r\n");
        return;
    }
    if (hfsr & HFSR_VECTTBL)  kprintf_polled("    [HFSR] VECTTBL  : BusFault on vector table read\r\n");
    if (hfsr & HFSR_FORCED)   kprintf_polled("    [HFSR] FORCED   : Escalated configurable fault\r\n");
    if (hfsr & HFSR_DEBUGEVT) kprintf_polled("    [HFSR] DEBUGEVT : Debug event occurred\r\n");
}

__attribute__((noreturn)) void fault_handler(const fault_stack_frame_t *frame,
                                               uint32_t exc_return,
                                               uint32_t fault_type) {
    uint32_t cfsr  = SCB_CFSR;
    uint32_t hfsr  = SCB_HFSR;
    uint32_t mmfar = SCB_MMFAR;
    uint32_t bfar  = SCB_BFAR;
    int from_psp   = (exc_return & 0x4u) != 0u;

    kprintf_polled("\r\n==================================================\r\n");
    kprintf_polled("  CPU FAULT: %s\r\n", fault_type_name(fault_type));
    kprintf_polled("==================================================\r\n");

    if (from_psp && g_current_task != NULL) {
        kprintf_polled("  Task       : %s (prio=%u)\r\n",
                       g_current_task->name ? g_current_task->name : "?",
                       g_current_task->priority);
    } else {
        kprintf_polled("  Context    : Handler / Kernel (MSP)\r\n");
    }

    kprintf_polled("  Stack Used : %s (frame=0x%08X, EXC_RETURN=0x%08X)\r\n",
                   from_psp ? "PSP" : "MSP",
                   (uint32_t)(uintptr_t)frame,
                   exc_return);

    kprintf_polled("\r\n  Stacked Registers:\r\n");
    kprintf_polled("    R0   = 0x%08X   R1   = 0x%08X\r\n", frame->r0,  frame->r1);
    kprintf_polled("    R2   = 0x%08X   R3   = 0x%08X\r\n", frame->r2,  frame->r3);
    kprintf_polled("    R12  = 0x%08X   LR   = 0x%08X\r\n", frame->r12, frame->lr);
    kprintf_polled("    PC   = 0x%08X   xPSR = 0x%08X\r\n", frame->pc,  frame->xpsr);

    kprintf_polled("\r\n  Fault Status Registers:\r\n");
    kprintf_polled("    CFSR  = 0x%08X\r\n", cfsr);
    kprintf_polled("    HFSR  = 0x%08X\r\n", hfsr);

    if (cfsr & CFSR_MMARVALID) {
        kprintf_polled("    MMFAR = 0x%08X\r\n", mmfar);
    } else {
        kprintf_polled("    MMFAR = <not valid>\r\n");
    }

    if (cfsr & CFSR_BFARVALID) {
        kprintf_polled("    BFAR  = 0x%08X\r\n", bfar);
    } else {
        kprintf_polled("    BFAR  = <not valid>\r\n");
    }

    kprintf_polled("\r\n");
    decode_cfsr(cfsr);
    decode_hfsr(hfsr);

    kprintf_polled("\r\n  Resolve PC with:\r\n");
    kprintf_polled("    arm-none-eabi-addr2line -e build/kernel.elf -f -p -i 0x%08X\r\n", frame->pc);
    kprintf_polled("  (If PC is bogus, check caller LR: 0x%08X)\r\n", frame->lr);
    kprintf_polled("==================================================\r\n");
    kprintf_polled("System halted.\r\n");

    __asm volatile("cpsid i" ::: "memory");
    for (;;) {
        __asm volatile("wfi");
    }
}
```

---

## Step 5 — Update `CMakeLists.txt`

Add `arch/cortex-m/fault.c` and `arch/cortex-m/fault_asm.S` to `SOURCES` in [`CMakeLists.txt`](file:///c:/git/Qemu_RTOS/CMakeLists.txt):

```cmake
set(SOURCES
    arch/cortex-m/context_switch.S
    arch/cortex-m/fault_asm.S
    arch/cortex-m/fault.c
    arch/cortex-m/port.c
    boot/startup.c
    ...
```

---

## Step 6 — Deliberate Fault & Stack-Canary Test Suite (`main.c`)

Because each fault halts the CPU after printing diagnostics, `main.c` should support **both**:
1. Interactive selection over UART (`0`–`7` via `uart0_getc()`, since Milestone 1 already built interrupt-driven RX!), **and**
2. Optional compile-time auto-selection (`#ifdef FAULT_TEST_SELECT`) for future automated QEMU scripts.

Here is the complete `main.c` for Milestone 5:

```c
#include "assert.h"
#include "fault.h"
#include "kprintf.h"
#include "port.h"
#include "sched.h"
#include "systick.h"
#include "task.h"
#include "uart.h"
#include <stddef.h>
#include <stdint.h>

#define RUNNER_STACK_SIZE   1024
#define WORKER_STACK_SIZE   512
#define OVERFLOW_STACK_SIZE 512

static uint32_t stack_runner[RUNNER_STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_worker[WORKER_STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_overflow[OVERFLOW_STACK_SIZE / sizeof(uint32_t)];

static tcb_t tcb_runner;
static tcb_t tcb_worker;
static tcb_t tcb_overflow;

/* ------------------------------------------------------------------ */
/*  Deliberate Fault Triggers                                         */
/* ------------------------------------------------------------------ */

/* 1. Null-pointer dereference -> MemManage (DACCVIOL, MMFAR=0) */
__attribute__((noinline)) static void fault_test_null_deref(void) {
    kprintf_polled("\r\n[TEST 1] Triggering NULL pointer dereference...\r\n");
    volatile uintptr_t addr = 0x00000000u;
    volatile uint32_t *ptr  = (volatile uint32_t *)addr;
    volatile uint32_t  val  = *ptr;
    (void)val;
}

/* 2. Divide by zero -> UsageFault (DIVBYZERO) */
__attribute__((noinline)) static void fault_test_div_zero(void) {
    kprintf_polled("\r\n[TEST 2] Triggering integer divide-by-zero...\r\n");
    volatile int32_t num = 42;
    volatile int32_t den = 0;
    volatile int32_t res = num / den;
    (void)res;
}

/* 3. Unaligned 32-bit access -> UsageFault (UNALIGNED) */
__attribute__((noinline)) static void fault_test_unaligned(void) {
    kprintf_polled("\r\n[TEST 3] Triggering unaligned 32-bit LDR...\r\n");
    static uint8_t buf[8] __attribute__((aligned(4))) = {1, 2, 3, 4, 5, 6, 7, 8};
    volatile uintptr_t addr = (uintptr_t)&buf[1];
    uint32_t val = 0u;
    /* Force a single 32-bit LDR so GCC cannot split into byte loads */
    __asm volatile("ldr %0, [%1]" : "=r"(val) : "r"(addr));
    (void)val;
}

/* 4. Execute from SRAM data -> MemManage (IACCVIOL via MPU XN=1) */
__attribute__((noinline)) static void fault_test_exec_data(void) {
    kprintf_polled("\r\n[TEST 4] Triggering execute-from-data (SRAM XN=1)...\r\n");
    /* 0x4770 = BX LR (valid Thumb opcode placed in .data) */
    static uint32_t data_code[2] = { 0x47704770u, 0x47704770u };
    void (*fn)(void) = (void (*)(void))((uintptr_t)data_code | 1u);
    fn();
}

/* 5. Stack overflow -> Canary / SP guard caught in sched_pick_next() */
__attribute__((noinline)) static void blow_stack_recursive(volatile uint32_t depth) {
    volatile uint32_t pad[8];
    for (uint32_t i = 0u; i < 8u; i++) {
        pad[i] = 0xBAD00000u + depth;
    }
    /* Yield on each frame so PendSV checks the canary right as stack_base[0] is hit */
    task_yield();
    blow_stack_recursive(depth + 1u);
    (void)pad[0];
}

/* 6. Bad function pointer (Thumb bit = 0 in executable Flash) -> UsageFault (INVSTATE) */
__attribute__((noinline)) static void fault_test_bad_fn_ptr(void) {
    kprintf_polled("\r\n[TEST 6] Triggering bad function pointer (Thumb bit = 0)...\r\n");
    /* Use an even address in executable Flash so MPU XN doesn't fire IACCVIOL first */
    volatile uintptr_t bad_addr = (uintptr_t)fault_test_bad_fn_ptr & ~(uintptr_t)1u;
    void (*fn)(void) = (void (*)(void))bad_addr;
    fn();
}

/* 7. HardFault escalation -> disable UsageFault, trigger div-by-zero -> HFSR.FORCED */
__attribute__((noinline)) static void fault_test_hardfault_escalation(void) {
    kprintf_polled("\r\n[TEST 7] Disabling UsageFault to force HardFault escalation...\r\n");
    volatile uint32_t *shcsr = (volatile uint32_t *)0xE000ED24u;
    *shcsr &= ~(1u << 18); /* clear USGFAULTENA */
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
    fault_test_div_zero();
}

/* ------------------------------------------------------------------ */
/*  Background Worker (exercises normal stack usage for HWM check)    */
/* ------------------------------------------------------------------ */

__attribute__((noinline)) static uint32_t use_some_stack(uint32_t n) {
    volatile uint32_t buf[12];
    for (uint32_t i = 0u; i < 12u; i++) {
        buf[i] = n + i;
    }
    return buf[5];
}

static void task_worker(void *arg) {
    (void)arg;
    uint32_t count = 0u;
    for (;;) {
        (void)use_some_stack(count++);
        task_delay(200);
    }
}

static volatile uint32_t g_trigger_overflow = 0u;

static void task_overflow_victim(void *arg) {
    (void)arg;
    while (!g_trigger_overflow) {
        task_delay(50);
    }
    kprintf_polled("\r\n[TEST 5] Overflowing 512-byte stack until canary trips...\r\n");
    blow_stack_recursive(0u);
}

static void print_hwm_report(void) {
    kprintf_polled("\r\n--- Stack High-Water-Mark Report ---\r\n");
    kprintf_polled("  %-10s peak_used = %u / %u bytes\r\n",
                   tcb_runner.name, task_stack_high_water_mark(&tcb_runner), tcb_runner.stack_size);
    kprintf_polled("  %-10s peak_used = %u / %u bytes\r\n",
                   tcb_worker.name, task_stack_high_water_mark(&tcb_worker), tcb_worker.stack_size);
    kprintf_polled("  %-10s peak_used = %u / %u bytes\r\n",
                   tcb_overflow.name, task_stack_high_water_mark(&tcb_overflow), tcb_overflow.stack_size);
}

static void print_menu(void) {
    kprintf_polled("\r\n=== Milestone 5: Robustness & Fault Test Menu ===\r\n");
    kprintf_polled("  [0] Print stack high-water marks (non-fatal)\r\n");
    kprintf_polled("  [1] Null dereference         -> MemManage (DACCVIOL, MMFAR=0)\r\n");
    kprintf_polled("  [2] Divide by zero           -> UsageFault (DIVBYZERO)\r\n");
    kprintf_polled("  [3] Unaligned access         -> UsageFault (UNALIGNED)\r\n");
    kprintf_polled("  [4] Execute from data        -> MemManage (IACCVIOL)\r\n");
    kprintf_polled("  [5] Stack overflow           -> Canary panic at context switch\r\n");
    kprintf_polled("  [6] Bad function pointer     -> UsageFault (INVSTATE)\r\n");
    kprintf_polled("  [7] HardFault escalation     -> HardFault (FORCED + DIVBYZERO)\r\n");
    kprintf_polled("Press key [0-7]: ");
}

static void run_selection(char choice) {
    switch (choice) {
    case '0': print_hwm_report(); break;
    case '1': fault_test_null_deref(); break;
    case '2': fault_test_div_zero(); break;
    case '3': fault_test_unaligned(); break;
    case '4': fault_test_exec_data(); break;
    case '5':
        g_trigger_overflow = 1u;
        for (;;) { task_delay(100); }
        break;
    case '6': fault_test_bad_fn_ptr(); break;
    case '7': fault_test_hardfault_escalation(); break;
    default:
        kprintf_polled("\r\nUnknown option '%c'\r\n", choice);
        break;
    }
}

static void task_fault_runner(void *arg) {
    (void)arg;

    /* Let Worker run at least once so its high-water mark is non-trivial */
    task_delay(20);

#ifdef FAULT_TEST_SELECT
    run_selection((char)('0' + FAULT_TEST_SELECT));
    for (;;) { task_delay(1000); }
#else
    print_menu();
    for (;;) {
        char ch = 0;
        if (uart0_getc(&ch) == 0) {
            kprintf_polled("%c\r\n", ch);
            run_selection(ch);
            print_menu();
        }
        task_delay(10);
    }
#endif
}

int main(void) {
    uart0_init();
    systick_init();
    fault_init();
    fault_enable_mpu_guards();
    sched_init();

    task_create(&tcb_runner, task_fault_runner, NULL, stack_runner, sizeof(stack_runner), 2, 5, "Runner");
    task_create(&tcb_worker, task_worker, NULL, stack_worker, sizeof(stack_worker), 3, 5, "Worker");
    task_create(&tcb_overflow, task_overflow_victim, NULL, stack_overflow, sizeof(stack_overflow), 1, 5, "Victim");

    sched_add_task(&tcb_runner);
    sched_add_task(&tcb_worker);
    sched_add_task(&tcb_overflow);

    port_start_scheduler(&tcb_runner);
    return 0;
}
```

> [!NOTE]
> `kprintf_polled()` in `lib/kprintf.c` does not currently implement `%-10s` left-alignment — use `%s` instead of `%-10s` in `print_hwm_report()` (e.g., `"  %s: peak_used = %u / %u bytes\r\n"`), otherwise `'%'` followed by `'-'` would hit the `default: '?'` case!

---

## Step 7 — Update Host Unit Tests (`tests/host/`)

Because `task.c` now calls `kprintf_polled()` on canary corruption, update your host stubs and add unit tests for stack painting, high-water-mark calculation, and canary detection.

1. **`tests/host/stubs/kprintf.h`**: add `void kprintf_polled(const char *fmt, ...);`
2. **`tests/host/test_stubs.c`**: add:
   ```c
   void kprintf_polled(const char *fmt, ...) {
       (void)fmt;
   }
   ```
3. **`tests/host/test_main.c`**: add tests verifying:
   - **`test_stack_paint_and_high_water_mark`**: create a task with a 256-byte (`64`-word) stack; confirm `stack[0] == STACK_CANARY_MAGIC` and `stack[1] == STACK_CANARY_MAGIC`, untouched region equals `STACK_PAINT_WORD`, and `task_stack_high_water_mark(&t)` equals `64` bytes (the 16-word initial frame). Then simulate writing 4 words below `t.sp` and verify `task_stack_high_water_mark(&t)` increases by `16` bytes (`80` bytes total).
   - **`test_stack_canary_valid_during_sched`**: run `sched_pick_next()` repeatedly with `g_current_task` set and confirm no false-positive panic occurs.

*(Note: testing an actual canary-failure `panic()` on host calls `abort()` unless your host test hooks `setjmp`/`longjmp` in `test_stubs.c` — optional, or verify canary panic directly in QEMU Test 5.)*

---

## Step 8 — Build, Run in QEMU, and Verify with `addr2line`

```powershell
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="cmake/arm-none-eabi.cmake" `
      -DCMAKE_MAKE_PROGRAM="C:/ProgramData/chocolatey/bin/ninja.exe"
cmake --build build
qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic
```

And rebuild/run host unit tests:
```powershell
cmake --build build_host
ctest --test-dir build_host --output-on-failure
```

### Expected Output & `addr2line` Verification

Press each key `0` through `7` (re-running QEMU after each fatal fault `1`–`7`):

1. **Test `[0]` (High-Water Mark):**
   Prints `peak_used = <bytes> / 1024` for `Runner`, `<bytes> / 512` for `Worker`, and `64 / 512` for `Victim`.
2. **Test `[1]` (Null Dereference):**
   - `CPU FAULT: MemManage`
   - `Stack Used : PSP (frame=0x2000...., EXC_RETURN=0xFFFFFFFD)`
   - `MMFAR = 0x00000000`
   - `[MMFSR] DACCVIOL` and `[MMFSR] MMARVALID`
3. **Test `[2]` (Divide by Zero):**
   - `CPU FAULT: UsageFault`
   - `[UFSR] DIVBYZERO`
4. **Test `[3]` (Unaligned Access):**
   - `CPU FAULT: UsageFault`
   - `[UFSR] UNALIGNED`
5. **Test `[4]` (Execute from Data):**
   - `CPU FAULT: MemManage`
   - `[MMFSR] IACCVIOL`
6. **Test `[5]` (Stack Overflow):**
   - `[STACK OVERFLOW] Task='Victim' canary[0] corrupted! expected=0xDEADC0DE actual=0xBAD000...`
   - `*** PANIC ***` -> `Message : Stack canary corrupted`
7. **Test `[6]` (Bad Function Pointer):**
   - `CPU FAULT: UsageFault`
   - `CFSR = 0x00020000` (`[UFSR] INVSTATE`)
   - `PC = 0x0000xxxx` (even address -> Thumb bit = 0, `xPSR = 0x00000000`)
   - `LR = 0x0000xxxx` (points right after `fn();` in `fault_test_bad_fn_ptr`)
8. **Test `[7]` (HardFault Escalation):**
   - `CPU FAULT: HardFault`
   - `[HFSR] FORCED` + `[UFSR] DIVBYZERO`

Now verify the printed `PC` (and for Test 6, `LR - 1` or `LR & ~1u`) with `addr2line`:

```powershell
arm-none-eabi-addr2line -e build/kernel.elf -f -p -i 0x<PRINTED_PC>
```

Expected output:

```text
fault_test_div_zero at c:/git/Qemu_RTOS/main.c:<line_of_num_div_den>
```

*(To exit QEMU at any time: `Ctrl+A`, then `X`.)*

---

## Troubleshooting

| Symptom | Likely Cause | Fix |
|---|---|---|
| Fault dump cuts off after ~64 characters | Fault handler or `panic()` called normal `kprintf()` (ring buffer) while `UART0_IRQ` was masked | Use `kprintf_polled()` everywhere in `fault.c` and `assert.c` |
| CPU hangs silently in `Default_Handler` instead of entering `HardFault_Handler` | Missing `.type HardFault_Handler, %function` in `fault_asm.S` (Thumb bit 0 not set in vector table) | Verify `.type <Handler>, %function` in `fault_asm.S` and check `kernel.map` / `arm-none-eabi-nm` shows odd addresses |
| `fault_test_null_deref()` does NOT fault | MPU guard Region 0 not enabled (`0x00000000` is Flash in `lm3s6965evb`) | Ensure `fault_enable_mpu_guards()` is called in `main()` |
| `fault_test_exec_data()` runs `BX LR` and returns instead of faulting | SRAM (`0x20000000`) is executable in default ARMv7-M map | Ensure MPU Region 1 sets `MPU_RASR_XN` on `0x20000000` |
| `fault_test_div_zero()` triggers a compile error or executes without faulting | Compiler constant-folded `42 / 0` or eliminated the division | Keep `num`, `den`, `res` as `volatile` |
| `fault_test_unaligned()` does not trigger `UNALIGNED` | Compiler emitted byte loads (`LDRB`) instead of 32-bit `LDR` | Use `__asm volatile("ldr %0, [%1]" : "=r"(val) : "r"(addr))` |
| Test 5 (`Victim`) crashes into another task's memory before canary check | `blow_stack_recursive()` did not yield before blowing past `stack_base` | Keep `task_yield()` inside `blow_stack_recursive()` |

---

## Acceptance Checklist

- [ ] **Clean build:** `cmake --build build` succeeds with zero warnings under `-Wall -Wextra -Werror`
- [ ] **Stack canary:** checked on every context switch in `sched_pick_next()`; Test 5 catches overflow and prints task name + expected/actual canary
- [ ] **High-water mark:** `task_stack_high_water_mark()` reports realistic peak stack bytes for active tasks
- [ ] **Assembly trampoline:** `fault_asm.S` tests `LR` bit 2 to extract `MSP` vs `PSP` frame and passes `(frame, exc_return, fault_type)` to C
- [ ] **Separate fault handlers & traps:** `MemManage`, `BusFault`, `UsageFault`, and `HardFault` enabled; `DIV_0_TRP` and `UNALIGN_TRP` active in `SCB->CCR`
- [ ] **All deliberate fault tests pass:** null dereference, divide-by-zero, unaligned access, execute-from-data, stack overflow, bad function pointer, and HardFault escalation all print decoded `CFSR`/`HFSR`/`MMFAR`/`BFAR`
- [ ] **`addr2line` matches source:** printed `PC` (or `LR` for bad function pointer) resolves to the exact offending line in `main.c`
- [ ] **Host tests pass:** `build_host` compiles and `ctest` passes with the new stack canary / HWM unit tests

---

## Key Concepts to Understand (Interview Prep)

1. **How `HardFault_Handler` extracts the faulting `PC` without clobbering it:**
   On exception entry, hardware pushes `R0–R3, R12, LR, PC, xPSR` onto either `MSP` or `PSP` and puts `EXC_RETURN` in `LR`. Bit 2 of `EXC_RETURN` (`0` = `MSP`, `1` = `PSP`) lets the assembly stub read the exact frame pointer (`MRS R0, MSP` or `MRS R0, PSP`) before any C prologue modifies `MSP`.
2. **Why `MemManage` / `BusFault` / `UsageFault` escalate to `HardFault` by default:**
   Until `SHCSR.{MEMFAULTENA, BUSFAULTENA, USGFAULTENA}` are set, every fault forces `HardFault` (`HFSR.FORCED = 1`). Even when escalated, the original cause bits are still preserved in `CFSR`.
3. **Why `MMARVALID` / `BFARVALID` must be checked before reading `MMFAR` / `BFAR`:**
   Hardware only latches the fault address for precise data faults (like `DACCVIOL` or `PRECISERR`); for `IACCVIOL` or `IMPRECISERR`, `MMFAR`/`BFAR` contain stale values.
4. **Why `addr2line` on `PC` fails for a bad function pointer (`INVSTATE`):**
   Jumping to `0x20000000` sets `PC = 0x20000000` (not in Flash `.text`), so `PC` alone isn't a source line — the stacked `LR` points back to the caller site that performed the bad indirect call.
5. **Canary vs Hardware MPU Stack Guard:**
   A canary at `stack_base` is cheap and portable, but only detects overflow **after** it occurred (on the next context switch) and can miss a jump that skips over the canary word. Checking `tcb->sp < stack_base + guard` catches pointer underflow too, and placing an MPU `No-Access` guard page below a task's stack (Milestone 6) catches overflow **on the exact offending `PUSH` instruction**.

---

## What Comes Next (Milestone 6 Preview)

Milestone 6 builds **ARINC 653-Style Spatial & Temporal Partitioning**:
- Static partition table (code/data/stack regions, major frame windows, member tasks)
- Major-frame partition scheduler driven by `sched_tick()`
- Full PMSAv7 MPU reprogramming on every partition switch
- Partition health monitor catching `MemManage` faults per partition without crashing sibling partitions
- Kernel-owned sampling and queuing ports for inter-partition communication
