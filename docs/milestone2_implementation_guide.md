# Milestone 2 — Tasks and the Context Switch
### Week 3 · Step-by-Step Implementation Guide

> **Goal:** By the end of this milestone your kernel will create two tasks,
> perform cooperative and preemptive context switches using PendSV, and prove
> that CPU registers survive every switch.

---

## Prerequisites Checklist

Before starting, confirm:

- [ ] `arm-none-eabi-gcc --version` works in your terminal
- [ ] QEMU boots `build/kernel.elf` and prints Milestone 1 banner over UART
- [ ] Milestone 1 ASSERT/panic works (intentional failure prints and halts)

---

## Overview of What You'll Build

```
arch/cortex-m/
  context_switch.S   ← PendSV handler in ARM Thumb assembly; save/restore R4–R11
  port.c             ← stack frame initialisation, SVC launch, priority setup
  port.h
kernel/
  task.c             ← TCB definition, task_create(), task_yield()
  task.h
  sched.c            ← sched_pick_next() — a minimal two-task round-robin for now
  sched.h
```

`main.c` will be updated to create two tasks and exercise cooperative then
preemptive switching.

---

## Conceptual Map — Read This First

Before writing code, build a clear mental model of every piece.

### The Two Stacks

| Stack | Register | Used by |
|-------|----------|---------|
| **Main Stack Pointer (MSP)**  | `Main Stack Pointer (MSP)` | Reset, all interrupt/exception handlers |
| **Program Stack Pointer (PSP)** | `Program Stack Pointer (PSP)` | Each task thread |

The kernel boots on Main Stack Pointer (MSP). When you launch the first task via SVC you switch
Thread mode to use Program Stack Pointer (PSP). Every task has its own Program Stack Pointer (PSP) that points into its own
stack array. PendSV handler runs on Main Stack Pointer (MSP) (Handler mode always uses Main Stack Pointer (MSP) on M3).

### Hardware Auto-Stacking on Exception Entry

When the CPU takes *any* exception (SVC, PendSV, SysTick, …) it automatically
pushes this 8-word frame onto the **active stack** (Program Stack Pointer (PSP) if the interrupted code
was in Thread mode using Program Stack Pointer (PSP), Main Stack Pointer (MSP) otherwise):

```
Offset from new SP   Register
+0x1C                xPSR   (bit 24 Thumb must be 1)
+0x18                PC     (return address / initial entry)
+0x14                LR     (link register at exception entry)
+0x10                R12
+0x0C                R3
+0x08                R2
+0x04                R1
+0x00                R0     ← Program Stack Pointer (PSP) points here after auto-push
```

PendSV must save **R4–R11** manually (the "callee-saved" regs that hardware
does not push). That is the entire context — 16 registers total.

### EXC_RETURN

When an exception handler executes `BX LR` and LR holds a special
`EXC_RETURN` value, the CPU knows to unstack the frame and return:

| Value | Meaning |
|-------|---------|
| `0xFFFFFFF9` | Return to Thread mode, use **Main Stack Pointer (MSP)** |
| `0xFFFFFFFD` | Return to Thread mode, use **Program Stack Pointer (PSP)** ← tasks use this |
| `0xFFFFFFF1` | Return to Handler mode, use Main Stack Pointer (MSP) |

You will use `0xFFFFFFFD` for every task return.

### Why PendSV — Not SysTick — for the Switch

SysTick is a periodic interrupt. If you switch contexts *inside* SysTick you
corrupt the auto-stacked frame that SysTick itself is currently using. Instead,
SysTick sets the **PENDSVSET** bit in `ICSR` and returns. Because PendSV is at
the **lowest** exception priority it fires only after all other pending
exceptions (including SysTick) have finished. The switch then happens on a
clean exception boundary.

### Priority Rules

| Exception | Priority Register | Recommended Value |
|-----------|-------------------|-------------------|
| SysTick | `SHPR3[31:24]` | `0xE0` (224, just above lowest) |
| PendSV | `SHPR3[23:16]` | `0xFF` (255, lowest possible) |

Both are in `SHPR3` at address `0xE000ED20`.

---

## Step 1 — Design the Task Control Block (TCB)

The TCB holds everything the kernel needs to remember about a suspended task.

### 1.1 — Fields You Need

| Field | Type | Purpose |
|-------|------|---------|
| `sp` | `uint32_t *` | Saved stack pointer — **must be first field** (assembly loads it at offset 0) |
| `state` | `task_state_t` | `READY`, `RUNNING`, `BLOCKED`, `DELAYED` |
| `priority` | `uint8_t` | Static priority (0 = highest in this project) |
| `base_priority` | `uint8_t` | Original priority before any inheritance boost |
| `delay` | `uint32_t` | Tick count remaining in `task_delay()` |
| `name` | `const char *` | Human-readable label for debug prints |
| `stack_base` | `uint32_t *` | Lowest address of this task's stack array |
| `stack_size` | `uint32_t` | Stack size in bytes |

### 1.2 — Create `kernel/task.h`

```c
#ifndef TASK_H
#define TASK_H

#include <stdint.h>

typedef enum {
    TASK_READY   = 0,
    TASK_RUNNING = 1,
    TASK_BLOCKED = 2,
    TASK_DELAYED = 3,
} task_state_t;

typedef struct task_tcb {
    uint32_t       *sp;            /* MUST be first — PendSV uses offset 0 */
    task_state_t    state;
    uint8_t         priority;
    uint8_t         base_priority;
    uint32_t        delay;
    const char     *name;
    uint32_t       *stack_base;
    uint32_t        stack_size;
} tcb_t;

/* Create a task.  stack[] is owned by the caller (static allocation). */
void task_create(tcb_t      *tcb,
                 void      (*entry)(void *arg),
                 void       *arg,
                 uint32_t   *stack,
                 uint32_t    stack_size,
                 uint8_t     priority,
                 const char *name);

/* Cooperative yield — sets PENDSVSET then returns. */
void task_yield(void);

/* Current running task pointer — set by the scheduler. */
extern tcb_t *g_current_task;

#endif /* TASK_H */
```

> [!IMPORTANT]
> `sp` **must** be the very first member of `tcb_t`. The assembly in
> `context_switch.S` reads `[r0, #0]` to get the saved Program Stack Pointer (PSP), so any padding
> before `sp` will silently corrupt the switch.

---

## Step 2 — Initialise the Task Stack Frame

Before a task ever runs, its stack must look exactly as if it had already been
interrupted and had its context saved — so that PendSV can "restore" it on the
first switch.

### 2.1 — Layout Diagram

Higher addresses are at the top of this diagram (stack grows downward).

```
stack[stack_words - 1]   ← top of stack array
                          (8-byte alignment padding if needed)
--- auto-stacked frame (hardware pops these on EXC_RETURN) ---
  xPSR  = 0x01000000     ← Thumb bit set, no active exception
  PC    = entry_fn       ← task entry point
  LR    = exit_trampoline← called if task returns (should panic)
  R12   = 0x00000000
  R3    = 0x00000000
  R2    = 0x00000000
  R1    = 0x00000000
  R0    = arg            ← passed as first argument
--- software-saved frame (PendSV pushes/pops these) ---
  R11   = 0x00000000
  R10   = 0x00000000
  R9    = 0x00000000
  R8    = 0x00000000
  R7    = 0x00000000
  R6    = 0x00000000
  R5    = 0x00000000
  R4    = 0x00000000     ← tcb->sp points here after init
```

### 2.2 — Implement `task_create()` in `kernel/task.c`

```c
#include "task.h"
#include <string.h>

tcb_t *g_current_task = NULL;

/* Called if a task entry function returns — should never happen. */
static void task_exit_error(void)
{
    /* Replace with ASSERT(0) once assert.h is available here. */
    for (;;) {}
}

void task_create(tcb_t      *tcb,
                 void      (*entry)(void *arg),
                 void       *arg,
                 uint32_t   *stack,
                 uint32_t    stack_size,
                 uint8_t     priority,
                 const char *name)
{
    uint32_t stack_words = stack_size / sizeof(uint32_t);
    uint32_t *top = stack + stack_words;

    /* Cortex-M ABI requires 8-byte stack alignment at function call.
       Align top down to 8 bytes, then lay out 16 words. */
    top = (uint32_t *)((uintptr_t)top & ~0x7u);

    /* Auto-stacked frame (high → low address) */
    *(--top) = 0x01000000u;              /* xPSR: Thumb bit set            */
    *(--top) = (uint32_t)entry;          /* PC                             */
    *(--top) = (uint32_t)task_exit_error;/* LR: trap if task returns       */
    *(--top) = 0x00000000u;              /* R12                            */
    *(--top) = 0x00000000u;              /* R3                             */
    *(--top) = 0x00000000u;              /* R2                             */
    *(--top) = 0x00000000u;              /* R1                             */
    *(--top) = (uint32_t)arg;            /* R0: task argument              */

    /* Software-saved frame: R11–R4 */
    *(--top) = 0x00000000u;              /* R11 */
    *(--top) = 0x00000000u;              /* R10 */
    *(--top) = 0x00000000u;              /* R9  */
    *(--top) = 0x00000000u;              /* R8  */
    *(--top) = 0x00000000u;              /* R7  */
    *(--top) = 0x00000000u;              /* R6  */
    *(--top) = 0x00000000u;              /* R5  */
    *(--top) = 0x00000000u;              /* R4  */

    tcb->sp           = top;
    tcb->state        = TASK_READY;
    tcb->priority     = priority;
    tcb->base_priority = priority;
    tcb->delay        = 0;
    tcb->name         = name;
    tcb->stack_base   = stack;
    tcb->stack_size   = stack_size;
}
```

> [!NOTE]
> `xPSR = 0x01000000` is the **only** safe value here. Bit 24 is the Thumb
> flag; it must be 1 or the CPU raises a UsageFault the instant it attempts
> to execute the first instruction of your task.

---

## Step 3 — Write the Minimal Scheduler

For Milestone 2 you only need a **round-robin** scheduler across the tasks you
create. The full O(1) priority scheduler comes in Milestone 3.

### 3.1 — Create `kernel/sched.h`

```c
#ifndef SCHED_H
#define SCHED_H

#include "task.h"
#include <stdint.h>

#define MAX_TASKS 8

void   sched_init(void);
void   sched_add_task(tcb_t *tcb);
tcb_t *sched_pick_next(void);   /* called by PendSV — returns next TCB */

#endif /* SCHED_H */
```

### 3.2 — Create `kernel/sched.c`

```c
#include "sched.h"
#include <stddef.h>

static tcb_t  *s_tasks[MAX_TASKS];
static uint8_t s_task_count = 0;
static uint8_t s_current_idx = 0;

void sched_init(void)
{
    s_task_count  = 0;
    s_current_idx = 0;
}

void sched_add_task(tcb_t *tcb)
{
    if (s_task_count < MAX_TASKS) {
        s_tasks[s_task_count++] = tcb;
    }
}

tcb_t *sched_pick_next(void)
{
    /* Simple round-robin: advance to next READY task. */
    uint8_t i;
    for (i = 0; i < s_task_count; i++) {
        s_current_idx = (s_current_idx + 1) % s_task_count;
        if (s_tasks[s_current_idx]->state == TASK_READY ||
            s_tasks[s_current_idx]->state == TASK_RUNNING) {
            return s_tasks[s_current_idx];
        }
    }
    return g_current_task; /* fallback: keep current */
}
```

---

## Step 4 — Write the PendSV Handler in Assembly

This is the most critical file in the milestone. Read every comment before
running the code.

### 4.1 — Create `arch/cortex-m/context_switch.S`

```asm
/* context_switch.S — Cortex-M3 PendSV context switch
 *
 * ABI contract with sched.c / task.c:
 *   g_current_task   → pointer to the OUTGOING tcb_t (sp at offset 0)
 *   sched_pick_next  → returns pointer to INCOMING tcb_t in R0
 */

    .syntax unified
    .thumb
    .text

    .extern g_current_task
    .extern sched_pick_next

    .global PendSV_Handler
    .type   PendSV_Handler, %function

PendSV_Handler:
    /* ── 1. Disable interrupts while we touch shared state ─────────────── */
    CPSID   I

    /* ── 2. Save outgoing task's callee-saved registers onto its Program Stack Pointer (PSP) ───── */
    MRS     R0, Program Stack Pointer (PSP)          /* R0 = current Program Stack Pointer (PSP) (points to auto-stacked frame) */
    STMDB   R0!, {R4-R11}   /* push R4–R11 below the hardware frame; R0 updated */

    /* ── 3. Save the updated Program Stack Pointer (PSP) back into the outgoing TCB (offset 0) ─── */
    LDR     R1, =g_current_task
    LDR     R1, [R1]         /* R1 = pointer to outgoing tcb_t              */
    STR     R0, [R1, #0]     /* tcb->sp = R0 (updated Program Stack Pointer (PSP))                  */

    /* ── 4. Pick the next task ─────────────────────────────────────────── */
    PUSH    {LR}             /* preserve EXC_RETURN across the C call       */
    BL      sched_pick_next  /* R0 = incoming tcb_t *                       */
    POP     {LR}

    /* ── 5. Update g_current_task ──────────────────────────────────────── */
    LDR     R1, =g_current_task
    STR     R0, [R1]         /* g_current_task = incoming tcb_t *           */

    /* ── 6. Restore incoming task's Program Stack Pointer (PSP) and callee-saved registers ──────── */
    LDR     R0, [R0, #0]     /* R0 = incoming tcb->sp                       */
    LDMIA   R0!, {R4-R11}   /* pop R4–R11; R0 advances past them           */
    MSR     Program Stack Pointer (PSP), R0          /* set Program Stack Pointer (PSP) to point at the auto-stacked frame  */

    /* ── 7. Re-enable interrupts and return ────────────────────────────── */
    CPSIE   I
    BX      LR               /* EXC_RETURN 0xFFFFFFFD → Thread mode, Program Stack Pointer (PSP)   */

    .size PendSV_Handler, . - PendSV_Handler
```

> [!WARNING]
> **STMDB vs PUSH**: `STMDB R0!, {R4-R11}` decrements *before* writing (like
> PUSH) and updates R0. Do **not** use `PUSH` here because PUSH operates on
> SP, not on the Program Stack Pointer (PSP) you read into R0. This is the most common mistake in
> this file.

---

## Step 5 — Set Exception Priorities and Launch the First Task

### 5.1 — Create `arch/cortex-m/port.h`

```c
#ifndef PORT_H
#define PORT_H

#include <stdint.h>
#include "task.h"

/* Configure SysTick and PendSV priorities, then launch first task via SVC. */
void port_start_scheduler(tcb_t *first_task);

/* Trigger a PendSV (yield request). */
void port_yield(void);

#endif /* PORT_H */
```

### 5.2 — Create `arch/cortex-m/port.c`

```c
#include "port.h"
#include "task.h"

/* System Control Block registers */
#define SHPR3    (*((volatile uint32_t *)0xE000ED20u))
#define ICSR     (*((volatile uint32_t *)0xE000ED04u))
#define PENDSVSET (1u << 28)

/* CONTROL register bit */
#define CONTROL_SPSEL (1u << 1)   /* 1 = Thread mode uses Program Stack Pointer (PSP) */

void port_yield(void)
{
    /* Request a PendSV exception — the actual switch happens when
       all higher-priority exceptions (including SysTick) have finished. */
    ICSR = PENDSVSET;
    /* Memory barrier: ensure the write is visible before we return. */
    __asm volatile ("dsb" ::: "memory");
    __asm volatile ("isb" ::: "memory");
}

/* ── SVC handler written in C ───────────────────────────────────────────── *
 * Called once by port_start_scheduler() via `SVC #0`.                      *
 * Sets Program Stack Pointer (PSP) = first_task->sp + 16 words (top of software-saved area),       *
 * switches CONTROL to Thread/Program Stack Pointer (PSP), then returns with EXC_RETURN 0xFFFFFFFD. *
 * The CPU then unstacks the auto-stacked frame and jumps to the task entry. */
__attribute__((naked))
void SVC_Handler(void)
{
    __asm volatile (
        "LDR     R0, =g_current_task    \n"
        "LDR     R0, [R0]               \n"  /* R0 = first tcb_t * */
        "LDR     R0, [R0, #0]           \n"  /* R0 = tcb->sp       */
        /* Skip the software-saved R4–R11 (8 words = 32 bytes)
           because we initialised them to zero — no need to load them. */
        "ADD     R0, R0, #32            \n"
        "MSR     Program Stack Pointer (PSP), R0                \n"  /* Program Stack Pointer (PSP) = top of auto-stacked frame */
        "MOV     R0, #2                 \n"  /* CONTROL: SPSEL=1 (Program Stack Pointer (PSP)), nPRIV=0 */
        "MSR     CONTROL, R0            \n"
        "ISB                            \n"
        "BX      LR                     \n"  /* EXC_RETURN 0xFFFFFFFD */
        ::: "r0", "memory"
    );
}

void port_start_scheduler(tcb_t *first_task)
{
    /* Set PendSV to lowest priority (0xFF) and SysTick just above (0xE0).
       Both are in SHPR3: bits [31:24] = SysTick, bits [23:16] = PendSV. */
    SHPR3 = (0xE0u << 24) | (0xFFu << 16);

    /* Point g_current_task at the first task before the SVC fires. */
    g_current_task = first_task;
    first_task->state = TASK_RUNNING;

    /* Trigger SVC #0 — CPU enters SVC_Handler, which sets up Program Stack Pointer (PSP),
       switches CONTROL, and returns to Thread mode on Program Stack Pointer (PSP). */
    __asm volatile ("SVC #0" ::: "memory");

    /* Execution never returns here. */
    for (;;) {}
}
```

> [!NOTE]
> `SVC_Handler` is declared `naked` because a normal C function prologue
> would corrupt R0 before the assembly reads it. Never add local variables
> or non-trivial C code inside a `naked` function.

---

## Step 6 — Wire `task_yield()` and Hook SysTick for Preemption

### 6.1 — Add `task_yield()` to `kernel/task.c`

```c
#include "port.h"   /* add this include */

void task_yield(void)
{
    if (g_current_task) {
        g_current_task->state = TASK_READY;
    }
    port_yield();   /* sets PENDSVSET; PendSV fires after this returns */
}
```

### 6.2 — Modify `SysTick_Handler` in `drivers/systick.c`

Add a single line to trigger a context switch on every tick (preemptive mode):

```c
#include "port.h"   /* add this include */

void SysTick_Handler(void)
{
    g_tick_count++;
    port_yield();   /* request preemptive switch */
}
```

> [!TIP]
> During Phase 1 (cooperative), you can guard `port_yield()` in SysTick
> behind a global flag (`g_preemptive_enabled`) and only flip it on once
> you've verified cooperative switching works.

---

## Step 7 — Update `main.c` to Create Two Tasks

### 7.1 — Task Stacks (static allocation)

Declare task stacks globally (never on the local C stack):

```c
#define TASK_STACK_SIZE 512   /* bytes */

static uint32_t task_a_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t task_b_stack[TASK_STACK_SIZE / sizeof(uint32_t)];

static tcb_t task_a_tcb;
static tcb_t task_b_tcb;
```

### 7.2 — Task Functions

```c
static void task_a(void *arg)
{
    (void)arg;
    for (;;) {
        kprintf("Task A running (tick=%u)\r\n", systick_get_ticks());
        task_yield();
    }
}

static void task_b(void *arg)
{
    (void)arg;
    for (;;) {
        kprintf("Task B running (tick=%u)\r\n", systick_get_ticks());
        task_yield();
    }
}
```

### 7.3 — `main()` Initialisation Sequence

```c
int main(void)
{
    uart0_init();
    systick_init();
    sched_init();

    kprintf("=== RTOS Kernel -- Milestone 2 ===\r\n");

    task_create(&task_a_tcb, task_a, NULL,
                task_a_stack, sizeof(task_a_stack), 1, "TaskA");
    task_create(&task_b_tcb, task_b, NULL,
                task_b_stack, sizeof(task_b_stack), 2, "TaskB");

    sched_add_task(&task_a_tcb);
    sched_add_task(&task_b_tcb);

    /* Hand off to the first task — never returns. */
    port_start_scheduler(&task_a_tcb);
}
```

---

## Step 8 — Update `CMakeLists.txt`

Add the new source files so they are compiled and linked:

```cmake
target_sources(kernel PRIVATE
    # ... existing sources ...
    arch/cortex-m/context_switch.S
    arch/cortex-m/port.c
    kernel/task.c
    kernel/sched.c
)
```

Also add the include directories if not already present:

```cmake
target_include_directories(kernel PRIVATE
    arch/cortex-m
    kernel
    drivers
    lib
)
```

---

## Step 9 — Build and Test (Phase 1: Cooperative)

### 9.1 — Build

```powershell
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="cmake/arm-none-eabi.cmake" `
      -DCMAKE_MAKE_PROGRAM="C:/ProgramData/chocolatey/bin/ninja.exe"
cmake --build build
```

Expect: clean build with no warnings under `-Wall -Wextra -Werror`.

### 9.2 — Run in QEMU

```powershell
qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic
```

Expected output (cooperative — tasks yield manually):

```
=== RTOS Kernel -- Milestone 2 ===
Task A running (tick=1)
Task B running (tick=2)
Task A running (tick=3)
Task B running (tick=4)
...
```

Tasks should alternate indefinitely. If only Task A prints, `sched_pick_next()`
is not advancing the index. If you get a HardFault immediately, see the
Troubleshooting section.

---

## Step 10 — Phase 2: Enable Preemption

Once cooperative switching is solid, enable preemption by ensuring
`SysTick_Handler` calls `port_yield()` unconditionally (or flip the guard
flag described in Step 6.2).

**Expected behaviour change:** tasks now switch without calling `task_yield()`
themselves. Remove the explicit `task_yield()` calls from both task functions
and confirm alternation continues driven only by SysTick.

---

## Step 11 — Register Survival Test

The context.md acceptance criteria requires verifying that **R4–R11 survive
a context switch**.

### 11.1 — Write a register test task

```c
static void task_reg_test(void *arg)
{
    (void)arg;
    /* Load known sentinel values into callee-saved registers. */
    __asm volatile (
        "MOV R4, #0x44444444  \n"
        "MOV R5, #0x55555555  \n"
        "MOV R6, #0x66666666  \n"
        "MOV R7, #0x77777777  \n"
        "MOV R8, #0x88888888  \n"
        "MOV R9, #0x99999999  \n"
        "MOV R10, #0xAAAAAAAA \n"
        "MOV R11, #0xBBBBBBBB \n"
        ::: "r4","r5","r6","r7","r8","r9","r10","r11"
    );

    task_yield();   /* switch away — another task runs — then come back */

    /* Verify registers are unchanged after the switch. */
    uint32_t r4, r5;
    __asm volatile ("MOV %0, R4" : "=r"(r4));
    __asm volatile ("MOV %0, R5" : "=r"(r5));

    if (r4 == 0x44444444u && r5 == 0x55555555u) {
        kprintf("REG TEST PASS: R4=0x%x R5=0x%x\r\n", r4, r5);
    } else {
        kprintf("REG TEST FAIL: R4=0x%x R5=0x%x\r\n", r4, r5);
    }

    for (;;) { task_yield(); }
}
```

Add this task alongside Task A and Task B in `main()`. Seeing `REG TEST PASS`
printed confirms the save/restore path is correct.

---

## Acceptance Checklist

Work through each item before committing:

- [ ] **Build is clean** — zero warnings under `-Wall -Wextra -Werror`
- [ ] **Cooperative switching** — Task A and Task B alternate output with explicit `task_yield()` calls
- [ ] **Preemptive switching** — same alternation with `task_yield()` removed, driven by SysTick alone
- [ ] **Register survival** — `REG TEST PASS` appears in UART output
- [ ] **No HardFault on startup** — if one occurs, check `xPSR` initial value and stack alignment
- [ ] **Tasks run indefinitely** — no lockup, no silent halt after a few switches

---

## Troubleshooting

### HardFault on first task launch (SVC returns)

| Check | What to look for |
|-------|-----------------|
| `xPSR` in initial frame | Must be `0x01000000` — not `0x00000000` |
| PC in initial frame | Should be the address of `task_a`, not 0 |
| Stack 8-byte aligned | `(uintptr_t)top & 7` must be 0 before writing the frame |
| `SVC_Handler` in vector table | Must be at index 11 (offset 0x2C), not 0 |

### Tasks switch once then lock up

- Check `sched_pick_next()`: is `s_current_idx` updating correctly?
- After the switch, is `g_current_task` updated to the incoming TCB?
- Is `task->state` being set to `TASK_READY` before yielding?

### Only the first task ever runs

- Confirm `sched_add_task()` is called for **both** tasks before `port_start_scheduler()`.
- Add a `kprintf` inside `sched_pick_next()` temporarily to see if it is called.

### Register test fails

- Double-check `STMDB` stores R4–R11 in correct order (R11 at the lowest address).
- Verify `LDMIA` restores in the same order.
- Ensure no C function call between loading and checking the registers clobbers them.

---

## Key Concepts to Understand (Interview Prep)

By the end of this milestone you should be able to explain:

1. **What hardware pushes vs what PendSV pushes** — 8 auto-stacked words (R0–R3, R12, LR, PC, xPSR) vs 8 manually-saved words (R4–R11).
2. **Why `xPSR` must have bit 24 set** — the CPU checks this flag and raises a UsageFault if Thumb mode is not asserted on first execution.
3. **Why PendSV, not SysTick, performs the switch** — avoids corrupting the SysTick exception frame; PendSV fires only after all higher-priority exceptions retire.
4. **The two EXC_RETURN values you care about** — `0xFFFFFFF9` (Thread/Main Stack Pointer (MSP)) and `0xFFFFFFFD` (Thread/Program Stack Pointer (PSP)).
5. **Why Main Stack Pointer (MSP) and Program Stack Pointer (PSP) are separate** — the kernel can always recover from a task stack overflow on Program Stack Pointer (PSP) because the kernel/interrupt stack on Main Stack Pointer (MSP) is untouched.
6. **Why `sp` must be the first TCB field** — `STR R0, [R1, #0]` and `LDR R0, [R0, #0]` in assembly use hard-coded offset 0; any other layout silently corrupts the switch.

---

## What Comes Next (Milestone 3 Preview)

Milestone 3 replaces the two-task round-robin with a full priority scheduler:
- 8 priority levels, per-level ready lists, an O(1) `pick_next` via CLZ
- `task_delay(ticks)` backed by a tick-ordered sleep list
- Idle task at the lowest priority
- Critical sections via PRIMASK save/restore

The TCB and PendSV handler you built here carry forward unchanged into
Milestone 3.

---

*Reference: ARMv7-M Architecture Reference Manual — B1.5 (exception model),
B3.2 (SCS registers), B3.4 (SysTick), Joseph Yiu — The Definitive Guide to
ARM Cortex-M3 and Cortex-M4 Processors (Chapter 8: Exceptions and Interrupts).*
