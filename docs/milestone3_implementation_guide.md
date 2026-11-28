# Milestone 3 — The Scheduler
### Week 4 · Step-by-Step Implementation Guide

> **Goal:** By the end of this milestone your kernel will have a full O(1)
> priority-based scheduler with 8 priority levels, round-robin time-slicing
> among equal-priority tasks, a `task_delay()` sleep mechanism with
> tick-wraparound-safe wake-up, an idle task, and properly documented
> critical sections.

---

## Prerequisites Checklist

Before starting, confirm:

- [ ] `cmake --build build` compiles cleanly with zero warnings under `-Wall -Wextra -Werror`
- [ ] QEMU boots `build/kernel.elf` and two tasks alternate output via preemptive SysTick switching
- [ ] Register survival test (`REG TEST PASS`) prints correctly
- [ ] You understand the existing round-robin `sched_pick_next()` in `kernel/sched.c` and how PendSV calls it

---

## Overview of What You'll Build

```
kernel/
  sched.h       ← REWRITE: priority bitmap, per-priority ready lists, O(1) pick
  sched.c       ← REWRITE: bitmap ops, ready/delay list management, idle task hooks
  task.h        ← MODIFY:  add list_node, wake_tick, TASK_SUSPENDED state
  task.c        ← MODIFY:  add task_delay(), update task_create()
  list.h        ← NEW:     intrusive doubly-linked list (circular sentinel)
  list.c        ← NEW:     list operations
arch/cortex-m/
  port.h        ← MODIFY:  add critical section macros
  port.c        ← MODIFY:  update SysTick hook
drivers/
  systick.c     ← MODIFY:  call sched_tick() from SysTick_Handler
main.c          ← REWRITE: demo tasks proving priority preemption and delay
```

---

## Conceptual Map — Read This First

### Why Replace the Milestone 2 Scheduler?

Your current scheduler is a flat round-robin over a task array. It has two problems:
1. **Finding the highest-priority task is O(n)** — it scans all tasks every switch
2. **No concept of sleeping or delayed tasks** — a task that calls `task_delay()` has no place to wait

Milestone 3 replaces this with an **O(1) bitmap-based priority scheduler** identical in concept to what production RTOSes (FreeRTOS, Zephyr, µC/OS) use.

### The Data Structures

```
Priority Bitmap (uint8_t for 8 levels):
  Bit 7  Bit 6  Bit 5  Bit 4  Bit 3  Bit 2  Bit 1  Bit 0
  Prio 7 Prio 6 Prio 5 Prio 4 Prio 3 Prio 2 Prio 1 Prio 0
  (low)                                              (highest)

  Bit is SET if that priority's ready list is non-empty.

Per-Priority Ready Lists (8 of them):
  ready_lists[0] → TaskH1 ⇄ TaskH2 ⇄ (sentinel)    ← highest priority
  ready_lists[1] → (empty)
  ready_lists[2] → TaskM1 ⇄ (sentinel)
  ...
  ready_lists[7] → IdleTask ⇄ (sentinel)            ← lowest priority

Delay List (single sorted list):
  delay_list → TaskD1(wake=1050) ⇄ TaskD2(wake=1200) ⇄ (sentinel)
```

### How `sched_pick_next()` Becomes O(1)

1. Read the priority bitmap (a single `uint8_t`)
2. Find the lowest set bit → that's the highest-priority level with a ready task
3. Take the **head** of that priority's ready list → that's the next task
4. For round-robin: rotate that task to the **tail** of the same list (so the next task at that priority runs next time)

Finding the lowest set bit uses a **Count Leading Zeros (CLZ)** operation or a simple lookup table. On Cortex-M3, the `CLZ` instruction is native.

### Tick-Wraparound-Safe Comparison

The 32-bit tick counter will wrap around from `0xFFFFFFFF` to `0x00000000` after ~49.7 days at 1 kHz. Your delay comparisons must handle this correctly.

**The safe comparison** uses unsigned subtraction:

```c
/* Returns true if tick 'a' is at or past tick 'b', handling wraparound */
static inline int tick_reached(uint32_t current, uint32_t target)
{
    return (int32_t)(current - target) >= 0;
}
```

This works because signed interpretation of the unsigned difference correctly handles the case where `current` has wrapped past `target`, as long as the delay is less than 2³¹ ticks (~24.8 days at 1 kHz).

### Critical Sections

A **critical section** is a code region where interrupts are disabled to prevent race conditions between thread code and ISR code (or between the scheduler and task code).

On Cortex-M3, you use `PRIMASK`:
- `CPSID I` — disable interrupts (set PRIMASK)
- `CPSIE I` — enable interrupts (clear PRIMASK)

But you must **save and restore** PRIMASK rather than blindly enabling, because critical sections may nest:

```c
uint32_t saved = port_enter_critical();   /* saves PRIMASK, then CPSID I */
/* ... protected code ... */
port_exit_critical(saved);                 /* restores PRIMASK */
```

**Rule:** Every critical section must be short (ideally < 20 instructions). Document *why* each one exists.

---

## Step 1 — Create the Intrusive Linked List (`kernel/list.h` / `kernel/list.c`)

The scheduler needs to manage per-priority ready lists and a delay list. An **intrusive doubly-linked circular list** is the standard RTOS approach — no memory allocation, O(1) insert and remove.

### 1.1 — Why Intrusive?

In an intrusive list, the list node is embedded **inside** the TCB struct itself. This means:
- No `malloc` ever (you're forbidden from dynamic allocation in this project)
- Given a node pointer, you can get back to the TCB via the `container_of` macro
- O(1) removal: a node can remove itself without searching

### 1.2 — Create `kernel/list.h`

```c
#ifndef LIST_H
#define LIST_H

#include <stdint.h>
#include <stddef.h>

/*
 * Intrusive doubly-linked circular list.
 *
 * Usage: embed a list_node_t inside your struct, then use the
 * container_of macro to get back to the containing struct.
 *
 * An empty list is a sentinel node whose next and prev point to itself.
 */

typedef struct list_node {
    struct list_node *next;
    struct list_node *prev;
} list_node_t;

/* Initialise a sentinel node (makes an empty list) */
static inline void list_init(list_node_t *sentinel)
{
    sentinel->next = sentinel;
    sentinel->prev = sentinel;
}

/* Returns 1 if the list is empty (sentinel points to itself) */
static inline int list_is_empty(const list_node_t *sentinel)
{
    return sentinel->next == sentinel;
}

/* Insert 'node' at the TAIL of the list (before sentinel).
   For round-robin: newly readied tasks go to the back of their priority queue. */
static inline void list_append(list_node_t *sentinel, list_node_t *node)
{
    node->prev = sentinel->prev;
    node->next = sentinel;
    sentinel->prev->next = node;
    sentinel->prev = node;
}

/* Insert 'node' at the HEAD of the list (after sentinel).
   Useful for re-inserting a task at front priority. */
static inline void list_prepend(list_node_t *sentinel, list_node_t *node)
{
    node->next = sentinel->next;
    node->prev = sentinel;
    sentinel->next->prev = node;
    sentinel->next = node;
}

/* Remove 'node' from whatever list it's in. O(1). */
static inline void list_remove(list_node_t *node)
{
    node->prev->next = node->next;
    node->next->prev = node->prev;
    node->next = node;  /* point to self — safe for double-remove checks */
    node->prev = node;
}

/* Return the first node in the list (the one after sentinel).
   Caller must check list_is_empty() first! */
static inline list_node_t *list_head(list_node_t *sentinel)
{
    return sentinel->next;
}

/*
 * container_of — given a pointer to a member field of a struct,
 * return a pointer to the containing struct.
 *
 * Example: given list_node_t *n that is the 'ready_node' field of tcb_t,
 *          tcb_t *t = CONTAINER_OF(n, tcb_t, ready_node);
 */
#define CONTAINER_OF(ptr, type, member) \
    ((type *)((char *)(ptr) - offsetof(type, member)))

#endif /* LIST_H */
```

### 1.3 — Create `kernel/list.c`

This file is intentionally minimal — all list operations are `static inline` in the header. But you need this file for host-side unit testing later.

```c
#include "list.h"

/* All operations are inline in list.h.
 * This file exists so the build system has a .c to compile
 * and for host-side unit tests to link against. */
```

> [!NOTE]
> All list functions are `static inline` in the header for performance (zero
> function-call overhead in the context switch path). The `.c` file is a
> placeholder for the build system and future unit tests.

---

## Step 2 — Add Critical Section Macros to `arch/cortex-m/port.h`

### 2.1 — What to Add

Open `arch/cortex-m/port.h` and add these critical section primitives:

```c
/*
 * Critical sections — save/restore PRIMASK.
 *
 * Usage:
 *   uint32_t key = port_enter_critical();
 *   // ... short protected section ...
 *   port_exit_critical(key);
 *
 * WHY save/restore instead of simply CPSIE I:
 *   Critical sections may nest. If an outer section already disabled
 *   interrupts, the inner section must NOT re-enable them on exit.
 *   Saving PRIMASK handles this correctly.
 */
static inline uint32_t port_enter_critical(void)
{
    uint32_t primask;
    __asm volatile (
        "MRS %0, PRIMASK \n"
        "CPSID I         \n"
        : "=r"(primask)
        :
        : "memory"
    );
    return primask;
}

static inline void port_exit_critical(uint32_t primask)
{
    __asm volatile (
        "MSR PRIMASK, %0 \n"
        :
        : "r"(primask)
        : "memory"
    );
}
```

### 2.2 — Your Updated `port.h` Should Look Like

```c
#ifndef PORT_H
#define PORT_H

#include <stdint.h>
#include "task.h"

/* Configure SysTick and PendSV priorities, then launch first task via SVC. */
void port_start_scheduler(tcb_t *first_task);

/* Trigger a PendSV (yield request). */
void port_yield(void);

/* Critical section: save PRIMASK, disable interrupts */
static inline uint32_t port_enter_critical(void)
{
    uint32_t primask;
    __asm volatile (
        "MRS %0, PRIMASK \n"
        "CPSID I         \n"
        : "=r"(primask) :: "memory"
    );
    return primask;
}

/* Critical section: restore PRIMASK */
static inline void port_exit_critical(uint32_t primask)
{
    __asm volatile (
        "MSR PRIMASK, %0 \n"
        :: "r"(primask) : "memory"
    );
}

#endif /* PORT_H */
```

> [!IMPORTANT]
> The `"memory"` clobber in both functions is essential. It tells the compiler
> not to reorder memory accesses across the critical section boundary. Without
> it, the compiler might hoist a shared-variable read above the `CPSID I`.

---

## Step 3 — Update the TCB (`kernel/task.h`)

You need to add fields to `tcb_t` for the new scheduler. The key additions are:
- An intrusive list node so the TCB can live in a ready list or delay list
- A `wake_tick` field for `task_delay()` support

### 3.1 — Your Updated `kernel/task.h`

```c
#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include "list.h"

/* Number of fixed priority levels (0 = highest, 7 = lowest) */
#define NUM_PRIORITIES  8

/* Default time slice in ticks for round-robin among equal-priority tasks */
#define TIME_SLICE_DEFAULT  5

typedef enum {
    TASK_READY     = 0,
    TASK_RUNNING   = 1,
    TASK_BLOCKED   = 2,
    TASK_DELAYED   = 3,
    TASK_SUSPENDED = 4,
} task_state_t;

typedef struct task_tcb {
    uint32_t       *sp;            /* MUST be first — PendSV uses offset 0 */
    task_state_t    state;
    uint8_t         priority;      /* current (possibly inherited) priority */
    uint8_t         base_priority; /* original assigned priority            */
    uint8_t         time_slice;    /* remaining ticks in current slice      */
    uint8_t         time_slice_reload; /* configured time slice length      */
    uint32_t        delay;         /* (legacy — can keep for compat)        */
    uint32_t        wake_tick;     /* tick at which a delayed task wakes    */
    list_node_t     ready_node;    /* node in a ready list or delay list    */
    const char     *name;
    uint32_t       *stack_base;
    uint32_t        stack_size;
} tcb_t;

/* Create a task. stack[] is owned by the caller (static allocation).
 * priority: 0 = highest, NUM_PRIORITIES-1 = lowest.
 * time_slice: ticks per round-robin rotation (0 = use default). */
void task_create(tcb_t      *tcb,
                 void      (*entry)(void *arg),
                 void       *arg,
                 uint32_t   *stack,
                 uint32_t    stack_size,
                 uint8_t     priority,
                 uint8_t     time_slice,
                 const char *name);

/* Cooperative yield — sets PENDSVSET then returns. */
void task_yield(void);

/* Delay the calling task for 'ticks' SysTick periods.
 * The task is removed from the ready list and placed on the delay list.
 * It is automatically moved back to the ready list when the tick count
 * reaches (current_tick + ticks). */
void task_delay(uint32_t ticks);

/* Current running task pointer — set by the scheduler. */
extern tcb_t *g_current_task;

#endif /* TASK_H */
```

### 3.2 — Design Decisions You Must Make

Before writing code, decide and write down (in a comment at the top of `task.h` or in a separate `docs/decisions.md`):

| Decision | Recommendation | Why |
|----------|---------------|-----|
| Priority ordering | 0 = highest, 7 = lowest | Matches ARM exception priority convention; CLZ finds the lowest-numbered set bit naturally |
| Time slice default | 5 ticks (5 ms at 1 kHz) | Small enough for responsiveness, large enough to amortise context-switch overhead |
| Number of priorities | 8 | Fits in a `uint8_t` bitmap; more than enough for this project |
| Idle task priority | 7 (lowest) | Runs only when no other task is ready |

---

## Step 4 — Rewrite the Scheduler (`kernel/sched.h` / `kernel/sched.c`)

This is the core of Milestone 3. Take your time — every line matters.

### 4.1 — Create `kernel/sched.h`

```c
#ifndef SCHED_H
#define SCHED_H

#include "task.h"
#include <stdint.h>

/*
 * O(1) Priority Scheduler
 *
 * Data structures:
 *   - 8 ready lists (one per priority level), each a circular doubly-linked list
 *   - A uint8_t bitmap where bit N is set if ready_lists[N] is non-empty
 *   - A single delay list for sleeping tasks
 *
 * sched_pick_next() is called by PendSV. It:
 *   1. Reads the bitmap
 *   2. Finds the highest-priority non-empty list (lowest set bit via CLZ)
 *   3. Returns the head of that list
 *   4. Rotates the list for round-robin among equal priorities
 */

/* Initialise all scheduler data structures. Call once before creating tasks. */
void sched_init(void);

/* Add a task to the appropriate ready list based on its priority.
 * Must be called after task_create() and before port_start_scheduler(). */
void sched_add_task(tcb_t *tcb);

/* Remove a task from the ready list (e.g., when blocking or delaying).
 * Updates the bitmap if the list becomes empty. */
void sched_remove_task(tcb_t *tcb);

/* Called by PendSV — returns the next task to run. O(1).
 * Performs round-robin rotation on the selected priority level. */
tcb_t *sched_pick_next(void);

/* Called from SysTick_Handler every tick.
 * - Decrements the current task's time slice; triggers PendSV if expired
 * - Walks the delay list and wakes tasks whose wake_tick has been reached */
void sched_tick(void);

/* Move a task from the ready list to the delay list.
 * Sets task state to TASK_DELAYED, records wake_tick. */
void sched_delay_task(tcb_t *tcb, uint32_t ticks);

/* Move a task from the delay list back to its ready list.
 * Called by sched_tick() when wake_tick is reached. */
void sched_wake_task(tcb_t *tcb);

/* Returns a pointer to the idle task TCB (created internally by sched_init). */
tcb_t *sched_get_idle_task(void);

#endif /* SCHED_H */
```

### 4.2 — Create `kernel/sched.c`

This is the longest file. Build it in sections.

#### Section A — Includes, Data Structures, and the Idle Task

```c
#include "sched.h"
#include "list.h"
#include "port.h"
#include "kprintf.h"
#include "systick.h"
#include <stddef.h>

/* ================================================================== */
/*  Priority Bitmap and Ready Lists                                    */
/* ================================================================== */

/*
 * ready_bitmap: bit N is set if ready_lists[N] is non-empty.
 *
 * Priority 0 = highest, 7 = lowest.
 * Bit 0 → priority 0 (highest)
 * Bit 7 → priority 7 (lowest, idle task)
 */
static uint8_t       ready_bitmap = 0;
static list_node_t   ready_lists[NUM_PRIORITIES];

/* ================================================================== */
/*  Delay List                                                         */
/* ================================================================== */

/*
 * Tasks in TASK_DELAYED state are on this list.
 * Insertion is unsorted — sched_tick() scans all entries each tick.
 * (For ≤8 delayed tasks this is fine. A sorted insertion would be
 *  O(n) on insert but O(1) on wake — optimise only if profiling shows need.)
 */
static list_node_t   delay_list;

/* ================================================================== */
/*  Idle Task                                                          */
/* ================================================================== */

#define IDLE_STACK_SIZE 256   /* bytes — idle task does almost nothing */
static uint32_t idle_stack[IDLE_STACK_SIZE / sizeof(uint32_t)];
static tcb_t    idle_tcb;

static void idle_task_fn(void *arg)
{
    (void)arg;
    for (;;) {
        /* The idle task does nothing. In a real system you might
         * execute WFI (Wait For Interrupt) to save power.
         * In QEMU this just spins. */
        __asm volatile ("wfi");
    }
}
```

> [!NOTE]
> The idle task uses `WFI` (Wait For Interrupt) which suspends the CPU until
> the next interrupt fires. In QEMU this is emulated correctly and prevents
> the host CPU from burning at 100% when the RTOS is idle.

#### Section B — Bitmap Helpers

```c
/* ================================================================== */
/*  Bitmap Helpers                                                     */
/* ================================================================== */

/*
 * find_highest_priority — returns the index (0–7) of the
 * highest-priority non-empty ready list.
 *
 * Uses __builtin_clz (Count Leading Zeros), which maps to the
 * CLZ instruction on Cortex-M3.
 *
 * __builtin_clz operates on a 32-bit unsigned int:
 *   - We shift bitmap into the top 8 bits so CLZ gives us the
 *     bit position relative to bit 0 of the bitmap.
 *   - Alternative: use a lookup table (shown in comments).
 */
static inline uint8_t find_highest_priority(void)
{
    /* Shift the 8-bit bitmap to the MSB of a 32-bit word.
     * __builtin_clz(0) is undefined — but we never call this
     * when bitmap is 0 because the idle task always keeps bit 7 set. */
    return (uint8_t)__builtin_clz((uint32_t)ready_bitmap << 24);
}

/*
 * Alternative if you don't want to use __builtin_clz:
 *
 * static const uint8_t clz_table[256] = {
 *     // precomputed: clz_table[bitmap] = index of lowest set bit
 *     // For 8 priorities, a simple loop also works:
 * };
 *
 * static inline uint8_t find_highest_priority(void)
 * {
 *     for (uint8_t i = 0; i < NUM_PRIORITIES; i++) {
 *         if (ready_bitmap & (1u << i)) return i;
 *     }
 *     return NUM_PRIORITIES - 1; // fallback to idle
 * }
 *
 * The loop version is O(NUM_PRIORITIES) but with 8 levels it is
 * effectively constant and may actually be faster than CLZ + shift.
 * Choose whichever you understand better.
 */
```

> [!TIP]
> For only 8 priority levels, the simple loop is perfectly fine and arguably
> clearer. The CLZ approach shines when you have 32 or 64 priority levels.
> Use whichever you're more comfortable explaining in an interview.

#### Section C — Init, Add, Remove

```c
/* ================================================================== */
/*  Scheduler Init / Add / Remove                                      */
/* ================================================================== */

void sched_init(void)
{
    /* Initialise all ready list sentinels */
    for (int i = 0; i < NUM_PRIORITIES; i++) {
        list_init(&ready_lists[i]);
    }

    /* Initialise delay list sentinel */
    list_init(&delay_list);

    /* Clear bitmap */
    ready_bitmap = 0;

    /* Create the idle task at the lowest priority.
     * It is always ready, ensuring the bitmap is never 0. */
    task_create(&idle_tcb, idle_task_fn, NULL,
                idle_stack, sizeof(idle_stack),
                NUM_PRIORITIES - 1,    /* priority 7 = lowest */
                TIME_SLICE_DEFAULT,
                "Idle");
    sched_add_task(&idle_tcb);
}

void sched_add_task(tcb_t *tcb)
{
    /*
     * CRITICAL SECTION: protects ready_lists[] and ready_bitmap.
     *
     * Why needed: sched_add_task() can be called from thread context
     * while SysTick_Handler (which calls sched_tick → sched_wake_task
     * → sched_add_task) can fire at any time.
     */
    uint32_t key = port_enter_critical();

    tcb->state = TASK_READY;
    tcb->time_slice = tcb->time_slice_reload;

    /* Append to the tail of the appropriate priority's ready list */
    list_append(&ready_lists[tcb->priority], &tcb->ready_node);

    /* Set the bitmap bit for this priority */
    ready_bitmap |= (1u << tcb->priority);

    port_exit_critical(key);
}

void sched_remove_task(tcb_t *tcb)
{
    /*
     * CRITICAL SECTION: protects ready_lists[] and ready_bitmap.
     *
     * Why needed: same as sched_add_task — concurrent access from
     * thread and ISR contexts.
     */
    uint32_t key = port_enter_critical();

    list_remove(&tcb->ready_node);

    /* If this priority's list is now empty, clear its bitmap bit */
    if (list_is_empty(&ready_lists[tcb->priority])) {
        ready_bitmap &= ~(1u << tcb->priority);
    }

    port_exit_critical(key);
}
```

#### Section D — `sched_pick_next()` (Called by PendSV)

```c
/* ================================================================== */
/*  sched_pick_next — called by PendSV (interrupts already disabled)   */
/* ================================================================== */

tcb_t *sched_pick_next(void)
{
    /*
     * No critical section needed here — PendSV runs at the lowest
     * exception priority and CPSID I is already set by the PendSV handler.
     */

    /* 1. Find the highest-priority non-empty list */
    uint8_t prio = find_highest_priority();

    /* 2. Get the head of that list — this is the next task to run */
    list_node_t *node = list_head(&ready_lists[prio]);
    tcb_t *next = CONTAINER_OF(node, tcb_t, ready_node);

    /* 3. Round-robin: move this task to the TAIL of its priority list.
     *    Next time we pick from this priority, the next task in line runs. */
    list_remove(node);
    list_append(&ready_lists[prio], node);

    return next;
}
```

> [!IMPORTANT]
> `sched_pick_next()` does **not** need its own critical section because it
> is only called from inside the PendSV handler, which has already executed
> `CPSID I`. Adding another `CPSID I` here would be harmless but wasteful.

#### Section E — `sched_tick()` (Called from SysTick)

```c
/* ================================================================== */
/*  sched_tick — called from SysTick_Handler every 1 ms                */
/* ================================================================== */

/*
 * Tick-wraparound-safe comparison.
 *
 * Returns 1 if 'current' has reached or passed 'target'.
 * Works correctly even when the tick counter wraps from 0xFFFFFFFF to 0.
 *
 * The trick: cast the unsigned difference to signed. If 'current' is
 * at or past 'target' (even after wraparound), the signed difference
 * is >= 0. This is valid as long as the delay is less than 2^31 ticks
 * (~24.8 days at 1 kHz), which is always true in practice.
 */
static inline int tick_reached(uint32_t current, uint32_t target)
{
    return (int32_t)(current - target) >= 0;
}

void sched_tick(void)
{
    uint32_t now = systick_get_ticks();

    /*
     * CRITICAL SECTION: protects the delay list and ready lists.
     *
     * Why needed: sched_tick() runs in SysTick handler (interrupt context).
     * Although SysTick has higher priority than PendSV, we still need to
     * protect against thread-context code (task_delay) that modifies
     * these lists with interrupts briefly enabled.
     */
    uint32_t key = port_enter_critical();

    /* ---- 1. Wake tasks whose delay has expired ---- */
    list_node_t *node = delay_list.next;
    while (node != &delay_list) {
        list_node_t *next_node = node->next;   /* save next before removal */
        tcb_t *tcb = CONTAINER_OF(node, tcb_t, ready_node);

        if (tick_reached(now, tcb->wake_tick)) {
            /* Remove from delay list */
            list_remove(node);

            /* Put back on its ready list */
            tcb->state = TASK_READY;
            tcb->time_slice = tcb->time_slice_reload;
            list_append(&ready_lists[tcb->priority], &tcb->ready_node);
            ready_bitmap |= (1u << tcb->priority);
        }

        node = next_node;
    }

    /* ---- 2. Time-slice accounting for the current task ---- */
    if (g_current_task != NULL &&
        g_current_task->state == TASK_RUNNING) {

        g_current_task->time_slice--;

        if (g_current_task->time_slice == 0) {
            /* Time slice expired — reset and request a context switch.
             * PendSV will call sched_pick_next(), which does
             * round-robin rotation on this priority's list. */
            g_current_task->time_slice = g_current_task->time_slice_reload;
            port_yield();
        }
    }

    port_exit_critical(key);
}
```

#### Section F — Delay and Wake

```c
/* ================================================================== */
/*  sched_delay_task / sched_wake_task                                  */
/* ================================================================== */

void sched_delay_task(tcb_t *tcb, uint32_t ticks)
{
    /*
     * CRITICAL SECTION: modifies ready list, delay list, and bitmap.
     */
    uint32_t key = port_enter_critical();

    /* Remove from ready list */
    list_remove(&tcb->ready_node);
    if (list_is_empty(&ready_lists[tcb->priority])) {
        ready_bitmap &= ~(1u << tcb->priority);
    }

    /* Calculate wake-up tick (wraparound-safe: unsigned addition wraps) */
    tcb->wake_tick = systick_get_ticks() + ticks;
    tcb->state = TASK_DELAYED;

    /* Add to delay list (unsorted — sched_tick scans everything) */
    list_append(&delay_list, &tcb->ready_node);

    port_exit_critical(key);
}

void sched_wake_task(tcb_t *tcb)
{
    /*
     * CRITICAL SECTION: modifies delay list, ready list, and bitmap.
     */
    uint32_t key = port_enter_critical();

    /* Remove from delay list */
    list_remove(&tcb->ready_node);

    /* Put back on ready list */
    tcb->state = TASK_READY;
    tcb->time_slice = tcb->time_slice_reload;
    list_append(&ready_lists[tcb->priority], &tcb->ready_node);
    ready_bitmap |= (1u << tcb->priority);

    port_exit_critical(key);
}

/* ================================================================== */
/*  Utility                                                            */
/* ================================================================== */

tcb_t *sched_get_idle_task(void)
{
    return &idle_tcb;
}
```

> [!WARNING]
> Every function that modifies `ready_bitmap`, `ready_lists[]`, or
> `delay_list` **must** be inside a critical section. If you forget,
> you will see random crashes, task starvation, or list corruption
> that is extremely hard to debug.

---

## Step 5 — Update `kernel/task.c`

### 5.1 — Add `task_delay()` and Update `task_create()`

```c
#include "task.h"
#include "sched.h"
#include "port.h"
#include "assert.h"
#include "kprintf.h"
#include <string.h>

tcb_t *g_current_task = NULL;

/* Called if a task entry function returns — should never happen. */
static void task_exit_error(void)
{
    ASSERT(0);
}

void task_yield(void)
{
    if (g_current_task) {
        g_current_task->state = TASK_READY;
    }
    port_yield();
}

void task_delay(uint32_t ticks)
{
    /*
     * Move the current task to the delay list and trigger a
     * context switch. The task will be woken automatically by
     * sched_tick() after 'ticks' SysTick periods.
     */
    ASSERT(g_current_task != NULL);
    ASSERT(ticks > 0);

    sched_delay_task(g_current_task, ticks);
    port_yield();   /* trigger PendSV — scheduler picks the next ready task */
}

void task_create(tcb_t      *tcb,
                 void      (*entry)(void *arg),
                 void       *arg,
                 uint32_t   *stack,
                 uint32_t    stack_size,
                 uint8_t     priority,
                 uint8_t     time_slice,
                 const char *name)
{
    ASSERT(priority < NUM_PRIORITIES);

    uint32_t stack_words = stack_size / sizeof(uint32_t);
    uint32_t *top = stack + stack_words;

    /* Cortex-M ABI requires 8-byte stack alignment */
    top = (uint32_t *)((uintptr_t)top & ~0x7u);

    /* Auto-stacked frame (high → low address) */
    *(--top) = 0x01000000u;              /* xPSR: Thumb bit set            */
    *(--top) = (uint32_t)entry;          /* PC                             */
    *(--top) = (uint32_t)task_exit_error;/* LR                             */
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

    tcb->sp              = top;
    tcb->state           = TASK_READY;
    tcb->priority        = priority;
    tcb->base_priority   = priority;
    tcb->time_slice      = (time_slice > 0) ? time_slice : TIME_SLICE_DEFAULT;
    tcb->time_slice_reload = tcb->time_slice;
    tcb->delay           = 0;
    tcb->wake_tick       = 0;
    tcb->name            = name;
    tcb->stack_base      = stack;
    tcb->stack_size      = stack_size;

    /* Initialise the list node to point to itself (safe state) */
    list_init(&tcb->ready_node);

    kprintf("[TASK] Created '%s' (prio=%u, slice=%u, stack=0x%x)\r\n",
            name, priority, tcb->time_slice, (uint32_t)stack);
}
```

---

## Step 6 — Update `drivers/systick.c`

Replace the direct time-slice logic in `SysTick_Handler` with a call to `sched_tick()`:

```c
#include "systick.h"
#include "sched.h"
#include "task.h"
#include <stdint.h>

/* SysTick registers */
#define SYST_CSR  (*(volatile uint32_t *)0xE000E010UL)
#define SYST_RVR  (*(volatile uint32_t *)0xE000E014UL)
#define SYST_CVR  (*(volatile uint32_t *)0xE000E018UL)

/* CSR bits */
#define SYST_CSR_ENABLE    (1u << 0)
#define SYST_CSR_TICKINT   (1u << 1)
#define SYST_CSR_CLKSOURCE (1u << 2)

#define SYSTICK_RELOAD 11999UL

static volatile uint32_t g_tick_count = 0;

void systick_init(void)
{
    SYST_CSR = 0;
    SYST_RVR = SYSTICK_RELOAD;
    SYST_CVR = 0;
    SYST_CSR = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
}

uint32_t systick_get_ticks(void)
{
    return g_tick_count;
}

void SysTick_Handler(void)
{
    g_tick_count++;

    /* Only process scheduler ticks once the scheduler is running */
    if (g_current_task != NULL) {
        sched_tick();
    }
}
```

> [!NOTE]
> The `#include "port.h"` is no longer needed here since `sched_tick()` now
> handles calling `port_yield()` internally. SysTick_Handler becomes a
> thin wrapper.

---

## Step 7 — Update `CMakeLists.txt`

Add the new `list.c` file to your build:

```cmake
set(SOURCES
    arch/cortex-m/context_switch.S
    boot/startup.c
    drivers/systick.c
    drivers/uart.c
    lib/ringbuf.c
    lib/kprintf.c
    lib/assert.c
    arch/cortex-m/port.c
    kernel/sched.c
    kernel/task.c
    kernel/list.c
    main.c
)
```

---

## Step 8 — Update `main.c` with Milestone 3 Demo Tasks

Your demo must prove three things:
1. **Priority preemption** — a high-priority periodic task preempts a low-priority busy loop
2. **Round-robin** — equal-priority tasks alternate
3. **task_delay()** — tasks sleep and wake correctly

### 8.1 — Design Your Demo Tasks

| Task | Priority | Behaviour | Purpose |
|------|----------|-----------|---------|
| `task_high` | 1 (high) | Prints message, calls `task_delay(500)`, repeats | Proves high-prio preempts low-prio, stays periodic |
| `task_mid_a` | 3 (medium) | Prints message, calls `task_delay(200)` | Proves round-robin among equal priority |
| `task_mid_b` | 3 (medium) | Prints message, calls `task_delay(200)` | Proves round-robin among equal priority |
| `task_low` | 5 (low) | Busy-loop printing periodically | Gets preempted by everyone above |
| Idle task | 7 (created by scheduler) | `WFI` loop | Runs when nothing else is ready |

### 8.2 — Write `main.c`

```c
#include <stdint.h>
#include <stddef.h>
#include "uart.h"
#include "systick.h"
#include "kprintf.h"
#include "assert.h"
#include "task.h"
#include "sched.h"
#include "port.h"

/* ================================================================== */
/*  Task Stacks (static allocation)                                    */
/* ================================================================== */

#define TASK_STACK_SIZE 512   /* bytes per task */

static uint32_t high_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t mid_a_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t mid_b_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t low_stack[TASK_STACK_SIZE / sizeof(uint32_t)];

static tcb_t high_tcb;
static tcb_t mid_a_tcb;
static tcb_t mid_b_tcb;
static tcb_t low_tcb;

/* ================================================================== */
/*  Task Functions                                                     */
/* ================================================================== */

/*
 * HIGH-PRIORITY PERIODIC TASK (priority 1)
 *
 * Prints a message every 500 ms. While sleeping, lower-priority
 * tasks run. When it wakes, it immediately preempts them.
 */
static void task_high(void *arg)
{
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[HIGH  prio=1] tick=%u count=%u\r\n",
                systick_get_ticks(), count++);
        task_delay(500);   /* sleep 500 ms */
    }
}

/*
 * MEDIUM-PRIORITY TASKS A and B (both priority 3)
 *
 * These two tasks have the same priority and demonstrate
 * round-robin time-slicing. They print and delay.
 */
static void task_mid_a(void *arg)
{
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[MID-A prio=3] tick=%u count=%u\r\n",
                systick_get_ticks(), count++);
        task_delay(200);   /* sleep 200 ms */
    }
}

static void task_mid_b(void *arg)
{
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[MID-B prio=3] tick=%u count=%u\r\n",
                systick_get_ticks(), count++);
        task_delay(200);   /* sleep 200 ms */
    }
}

/*
 * LOW-PRIORITY BUSY-LOOP TASK (priority 5)
 *
 * Runs only when no higher-priority task is ready.
 * Prints periodically to show it's alive but gets preempted
 * whenever a higher-priority task wakes from delay.
 */
static void task_low(void *arg)
{
    (void)arg;
    uint32_t count = 0;
    uint32_t last_print = 0;
    for (;;) {
        uint32_t now = systick_get_ticks();
        /* Print roughly every 100 ticks to avoid flooding UART */
        if (now - last_print >= 100) {
            kprintf("[LOW   prio=5] tick=%u count=%u (busy loop)\r\n",
                    now, count++);
            last_print = now;
        }
    }
}

/* ================================================================== */
/*  main                                                               */
/* ================================================================== */

int main(void)
{
    /* ---- 1. Init hardware ---- */
    uart0_init();
    systick_init();

    kprintf("\r\n========================================\r\n");
    kprintf("  RTOS Kernel -- Milestone 3: Scheduler\r\n");
    kprintf("========================================\r\n\r\n");

    /* ---- 2. Init scheduler (creates idle task at priority 7) ---- */
    sched_init();

    /* ---- 3. Create application tasks ---- */
    task_create(&high_tcb, task_high, NULL,
                high_stack, sizeof(high_stack),
                1, 5, "High");

    task_create(&mid_a_tcb, task_mid_a, NULL,
                mid_a_stack, sizeof(mid_a_stack),
                3, 5, "Mid-A");

    task_create(&mid_b_tcb, task_mid_b, NULL,
                mid_b_stack, sizeof(mid_b_stack),
                3, 5, "Mid-B");

    task_create(&low_tcb, task_low, NULL,
                low_stack, sizeof(low_stack),
                5, 5, "Low");

    /* ---- 4. Add tasks to scheduler ---- */
    sched_add_task(&high_tcb);
    sched_add_task(&mid_a_tcb);
    sched_add_task(&mid_b_tcb);
    sched_add_task(&low_tcb);

    kprintf("\r\n[KERNEL] Starting scheduler...\r\n\r\n");

    /* ---- 5. Launch! ---- */
    port_start_scheduler(&high_tcb);

    /* Should never reach here */
    for (;;) {}
    return 0;
}
```

---

## Step 9 — Build and Test

### 9.1 — Build

```powershell
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="cmake/arm-none-eabi.cmake" `
      -DCMAKE_MAKE_PROGRAM="C:/ProgramData/chocolatey/bin/ninja.exe"
cmake --build build
```

Expect: **clean build with zero warnings.**

If you get errors:
- **Undefined reference to `list_init`**: Check that `kernel/list.c` is in `CMakeLists.txt` SOURCES
- **Implicit declaration of `sched_tick`**: Check that `sched.h` is included in `systick.c`
- **`NUM_PRIORITIES` undeclared**: Check the include chain: `systick.c → sched.h → task.h` (where `NUM_PRIORITIES` is defined)

### 9.2 — Run in QEMU

```powershell
qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic
```

### 9.3 — What to Expect

You should see output like this (tick values will vary):

```
========================================
  RTOS Kernel -- Milestone 3: Scheduler
========================================

[TASK] Created 'Idle' (prio=7, slice=5, stack=0x...)
[TASK] Created 'High' (prio=1, slice=5, stack=0x...)
[TASK] Created 'Mid-A' (prio=3, slice=5, stack=0x...)
[TASK] Created 'Mid-B' (prio=3, slice=5, stack=0x...)
[TASK] Created 'Low' (prio=5, slice=5, stack=0x...)

[KERNEL] Starting scheduler...

[HIGH  prio=1] tick=10 count=0
[MID-A prio=3] tick=11 count=0
[MID-B prio=3] tick=12 count=0
[LOW   prio=5] tick=112 count=0 (busy loop)
[MID-A prio=3] tick=211 count=1
[MID-B prio=3] tick=212 count=1
[LOW   prio=5] tick=312 count=1 (busy loop)
[MID-A prio=3] tick=411 count=2
[MID-B prio=3] tick=412 count=2
[HIGH  prio=1] tick=510 count=1       ← HIGH wakes, preempts everyone
[LOW   prio=5] tick=512 count=2 (busy loop)
...
```

### 9.4 — Verification Checklist

Observe the output and confirm:

- [ ] **Priority preemption works:** `[HIGH]` prints immediately upon waking from `task_delay(500)`, preempting `[LOW]`'s busy loop
- [ ] **Round-robin works:** `[MID-A]` and `[MID-B]` alternate at the same priority level
- [ ] **task_delay() works:** tasks sleep for approximately the expected number of ticks
- [ ] **Idle task exists:** No crash when all application tasks are delayed (QEMU doesn't crash/hang)
- [ ] **Low-priority task runs:** `[LOW]` prints only during gaps when no higher-priority task is ready
- [ ] **No HardFaults or hangs**

Press `Ctrl-A X` to quit QEMU.

---

## Step 10 — Write Host Unit Tests (Optional but Recommended)

The project plan requires host unit tests that prove scheduler correctness *without QEMU*. This means compiling `sched.c`, `list.c`, and `task.c` on your host PC and calling scheduler functions directly.

### 10.1 — What to Test

| Test Case | What It Proves |
|-----------|---------------|
| Empty scheduler returns idle task | Bitmap with only idle set works |
| Adding a high-priority task makes it run next | Bitmap selection correct |
| Two equal-priority tasks round-robin | List rotation in pick_next |
| Delayed task does not appear in pick_next | Delay list isolation |
| Wake a delayed task at the right tick | tick_reached() wraparound |
| Tick counter wraparound (0xFFFFFFFF → 0x00000000) | Signed subtraction trick |

### 10.2 — Wraparound Test Strategy

To test tick wraparound without waiting 49 days:

```c
/* In your test, manually set the tick counter close to wraparound */
// Suppose current tick = 0xFFFFFFF0 (16 ticks before wrap)
// task_delay(32) → wake_tick = 0xFFFFFFF0 + 32 = 0x00000010

// At tick 0xFFFFFFF0: tick_reached(0xFFFFFFF0, 0x10) → (int32_t)(0xFFFFFFE0) < 0 → false ✓
// At tick 0x00000010: tick_reached(0x10, 0x10) → (int32_t)(0x00000000) >= 0 → true ✓
// At tick 0x00000020: tick_reached(0x20, 0x10) → (int32_t)(0x00000010) >= 0 → true ✓
```

### 10.3 — Stubbing Hardware for Host Tests

To compile the scheduler on the host, you need stubs for:

```c
/* test_stubs.c — hardware stubs for host-side testing */
#include <stdint.h>

static uint32_t fake_tick = 0;
uint32_t systick_get_ticks(void) { return fake_tick; }
void     set_fake_tick(uint32_t t) { fake_tick = t; }

/* Critical section stubs (no-ops on host — single-threaded test) */
uint32_t port_enter_critical(void) { return 0; }
void     port_exit_critical(uint32_t k) { (void)k; }

/* port_yield stub */
void port_yield(void) { /* no-op in test */ }
```

> [!TIP]
> Create a `tests/host/` directory with these test files. Use Unity or a
> simple `assert()` framework. The goal is to exercise scheduler decisions
> without any hardware dependency.

---

## Troubleshooting

### HardFault immediately on first task switch

| Check | What to look for |
|-------|-----------------|
| `ready_node` initialised? | `list_init(&tcb->ready_node)` must be called in `task_create()` |
| Bitmap not zero? | Idle task must be added in `sched_init()` — verify bitmap ≠ 0 |
| `CONTAINER_OF` offset correct? | Print `offsetof(tcb_t, ready_node)` and verify it matches |

### Only the idle task ever runs

- Check that `sched_add_task()` is called for each application task **after** `task_create()`
- Check that `ready_bitmap` has the correct bits set — add a temporary `kprintf("bitmap=0x%x\r\n", ready_bitmap)` inside `sched_pick_next()`

### Tasks never wake from `task_delay()`

- Verify `SysTick_Handler` calls `sched_tick()`
- Inside `sched_tick()`, temporarily print the delay list contents and tick values
- Check that `wake_tick` is computed correctly: `systick_get_ticks() + ticks`

### Two same-priority tasks don't alternate (one starves)

- Verify `list_remove` + `list_append` in `sched_pick_next()` correctly rotates the list
- Add a `kprintf` in `sched_pick_next` to print which task is selected each time

### Crashes during `sched_tick()` or `sched_add_task()`

- Missing critical section — ensure `port_enter_critical()` / `port_exit_critical()` wrap all list modifications
- Double-remove from list — ensure `list_remove()` sets `node->next = node->prev = node` (safe for idempotent removal)

---

## Critical Section Audit

After your code works, audit every critical section and document why it exists:

| Location | Why Protected |
|----------|--------------|
| `sched_add_task()` | Modifies ready_lists[] and bitmap — could race with SysTick calling sched_tick() |
| `sched_remove_task()` | Same as above |
| `sched_delay_task()` | Moves task between ready and delay lists — races with both SysTick and PendSV |
| `sched_wake_task()` | Moves task between delay and ready lists — same races |
| `sched_tick()` | Walks delay_list and modifies ready_lists — called from ISR context |
| `sched_pick_next()` | Called inside PendSV with CPSID I already set — no extra section needed |

---

## Acceptance Checklist

Work through each item before committing:

- [ ] **Build is clean** — zero warnings under `-Wall -Wextra -Werror`
- [ ] **Priority preemption** — high-priority periodic task preempts low-priority busy loop and stays periodic
- [ ] **Round-robin** — two equal-priority tasks alternate execution
- [ ] **task_delay()** — tasks sleep for the correct number of ticks and wake on schedule
- [ ] **Idle task** — system doesn't crash when all app tasks are delayed
- [ ] **No task starvation** — low-priority task still gets CPU time when higher-priority tasks are sleeping
- [ ] **Critical sections documented** — every `port_enter_critical()` has a comment explaining the race it prevents
- [ ] **(Recommended) Host unit tests** — scheduler picks correct task for scripted ready/block/unblock sequences, including tick wraparound

---

## Key Concepts to Understand (Interview Prep)

By the end of this milestone you should be able to explain:

1. **Why a bitmap makes scheduling O(1)** — finding the highest-priority ready task requires only a CLZ instruction on the bitmap, regardless of the number of tasks.

2. **How round-robin works within a priority level** — tasks at the same priority are in a circular list; the scheduler takes from the head and puts the running task at the tail after its time slice expires.

3. **Why tick-wraparound-safe comparison uses signed casting** — `(int32_t)(current - target) >= 0` correctly handles the case where `current` has wrapped past `target` because signed interpretation of the unsigned difference maps the "past" region to positive values.

4. **Why critical sections use PRIMASK save/restore, not just CPSID/CPSIE** — nested critical sections: if outer code already disabled interrupts, the inner section must not re-enable them on exit.

5. **What the idle task is for** — it guarantees the scheduler's bitmap is never zero (always has at least one ready task), and in a real system it would trigger low-power sleep via `WFI`.

6. **What happens if a critical section is too long** — higher-priority interrupts are delayed (jitter), breaking real-time guarantees. This is why all critical sections in an RTOS kernel must be bounded and short.

---

## What Comes Next (Milestone 4 Preview)

Milestone 4 adds synchronisation primitives on top of this scheduler:
- **Counting semaphore** with priority-ordered wait list and timeouts
- **Mutex** with ownership checking and **transitive** priority inheritance
- **Fixed-size message queue** with blocking send/receive

The ready/delay list infrastructure and critical section patterns you built here are reused directly by the semaphore and mutex wait lists.

---

*Reference: ARMv7-M Architecture Reference Manual — B1.5 (exception priorities),
ARM Cortex-M3 Generic User Guide — Section 4.3 (SysTick), Joseph Yiu —
The Definitive Guide to ARM Cortex-M3 and Cortex-M4 Processors (Chapter 10:
OS Support Features).*
