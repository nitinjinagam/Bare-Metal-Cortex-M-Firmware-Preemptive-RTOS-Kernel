# Milestone 4 — Synchronization Primitives & Priority Inheritance
### Week 5 · Step-by-Step Implementation Guide

> **Goal:** By the end of this milestone your kernel will provide three static,
> deterministic synchronization primitives — **Counting Semaphore**, **Mutex with
> Transitive Priority Inheritance**, and **Fixed-Size Message Queue** — with
> priority-ordered wait lists, tick-wraparound-safe timeouts, explicit `_from_isr`
> variants, and QEMU demos proving priority-inversion mitigation and zero-loss
> producer/consumer messaging.

---

## Prerequisites Checklist

Before starting, confirm:

- [ ] `cmake --build build` compiles cleanly with zero warnings under `-Wall -Wextra -Werror`
- [ ] Milestone 3 runs cleanly in QEMU: High-A/B preempt Low, Mid-A/B alternate round-robin, and `task_delay()` wakes at the expected ticks
- [ ] You understand how `ready_node`, `ready_bitmap`, `delay_list`, `sched_pick_next()`, and `port_enter_critical()` / `port_exit_critical()` work in [`kernel/sched.c`]
- [ ] You know why `kernel/` code should remain architecture-independent C (calling `port_*` hooks rather than embedding ARM assembly inside `sem.c`, `mutex.c`, or `queue.c`)

---

## Overview of What You'll Build

```
kernel/
  rtos_err.h    ← NEW:     unified error codes (RTOS_OK, RTOS_ERR_TIMEOUT, RTOS_ERR_ISR, ...) and wait constants
  task.h        ← MODIFY:  add wait_node, wait_list, waiting_mutex, held_mutexes, wait_data, wait_status, wait_timeout_cb
  task.c        ← MODIFY:  initialize the new TCB synchronization fields in task_create()
  sched.h       ← MODIFY:  declare sched_block_current(), sched_unblock_task(), sched_set_priority(), sched_wait_list_insert()
  sched.c       ← MODIFY:  implement blocking/unblocking, priority updates, and timeout cancellation for blocked tasks
  sem.h / .c    ← NEW:     counting semaphore (sem_init, sem_take, sem_give, sem_give_from_isr, sem_take_from_isr)
  mutex.h / .c  ← NEW:     mutex with ownership checks and transitive priority inheritance (A → B → C)
  queue.h / .c  ← NEW:     fixed-size static message queue with copy semantics and _from_isr variants
arch/cortex-m/
  port.h        ← MODIFY:  add port_in_isr() reading IPSR so kernel/ stays hardware-agnostic
CMakeLists.txt  ← MODIFY:  add sem.c, mutex.c, queue.c
main.c          ← REWRITE: acceptance demos (priority inversion w/ & w/o PI, A→B→C chain, bounded queue stress test)
tests/host/     ← NEW:     host-side unit tests for semaphore, transitive mutex inheritance, queue, and error paths
```

---

## Conceptual Map — Read This First

Before writing any code, build a clear mental model of the five design problems Milestone 4 solves.

### 1. Why Tasks Need TWO List Nodes (`ready_node` vs `wait_node`)

In Milestone 3, a task was either on a `ready_lists[prio]` OR on `delay_list` — never both at the same time. So a single `ready_node` inside `tcb_t` was enough.

In Milestone 4, a task can call `sem_take(&sem, 100)` — **"block on this semaphore, OR wake me up after 100 ticks if nobody gives it."**

While waiting, that task is simultaneously waiting on **two** lists:
1. The primitive's priority-ordered `wait_list` (via `tcb->wait_node`)
2. The scheduler's `delay_list` (via `tcb->ready_node`)

```
                    ┌──────────────────────────────────────────┐
                    │                  tcb_t                   │
                    │                                          │
  ready_lists[p] ◄──┼──► ready_node   (ready OR delay_list)    │
  or delay_list     │                                          │
                    │    wait_node    (sem/mutex/queue wait) ──┼──► primitive.wait_list
                    └──────────────────────────────────────────┘
```

Whichever event happens **first** removes the task from **both** lists inside a critical section:
- If `sem_give()` runs first: removes `task->wait_node` from `sem->wait_list` AND removes `task->ready_node` from `delay_list` (via `list_remove()`, which is a safe no-op if `ready_node` was self-linked for `RTOS_WAIT_FOREVER`), sets `wait_status = RTOS_OK`, and puts the task back on `ready_lists[prio]`.
- If `sched_tick()` sees the timeout expire first: removes `task->ready_node` from `delay_list` AND removes `task->wait_node` from `sem->wait_list`, keeps `wait_status = RTOS_ERR_TIMEOUT`, and puts the task back on `ready_lists[prio]`.

Because both paths run inside a `PRIMASK` critical section, they can never race with each other.

---

### 2. Direct Handoff (Preventing "Stolen Wakeups")

Consider a naive `sem_give()`:
1. Increment `sem->count` from `0` to `1`.
2. Wake high-priority waiter `H` (put `H` on `ready_lists`).
3. `H` wakes up and tries to decrement `sem->count`...

**What goes wrong?** If an interrupt or another task runs `sem_take(&s, 0)` before `H` gets scheduled, it steals `sem->count = 1`, and `H` wakes up to an empty semaphore!

Production RTOSes avoid this with **direct handoff**:
- When `sem_give()` sees `wait_list` is **non-empty**, it does **NOT** increment `sem->count`. Instead, it pops the highest-priority waiter `W`, sets `W->wait_status = RTOS_OK`, and unblocks `W`. Ownership of that token transfers directly to `W`.
- Similarly, in `mutex_unlock()`, if `wait_list` is non-empty, ownership transfers directly (`m->owner = W`) before `W` even resumes.
- In `queue_send()`, if a receiver `R` is already blocked on `recv_wait_list`, `queue_send()` copies the message directly into `R->wait_data` and unblocks `R`!

Result: **Zero stolen wakeups, strict priority ordering, and no retry loops.**

---

### 3. Counting Semaphore vs. Mutex (Ownership Matters!)

| Property | Counting Semaphore | Mutex |
|----------|-------------------|-------|
| Purpose | Signaling / counting available resources (e.g., 0..N tokens) | Mutual exclusion protecting a shared resource (binary: free or owned) |
| Ownership | **None** — Task A (or an ISR) can `give` what Task B `took` | **Strict** — only the task that called `mutex_lock()` may call `mutex_unlock()` |
| Usable from ISR? | `sem_give_from_isr()` / `sem_take_from_isr()` are valid | **Never** — an ISR is not a task and cannot own a mutex |
| Priority Inversion? | Possible (no owner known, so nobody can be boosted) | **Prevented** via Priority Inheritance |

---

### 4. Priority Inversion & Transitive Priority Inheritance

#### What is Unbounded Priority Inversion?
Suppose three tasks exist: **H** (prio 1, high), **M** (prio 3, medium), **L** (prio 5, low).

```
WITHOUT PRIORITY INHERITANCE:
Tick 0:   L locks Mutex M1.
Tick 10:  H wakes, calls mutex_lock(&M1) → H blocks waiting for L.
Tick 15:  M wakes (CPU-bound, needs no mutex!).
          Because prio(M)=3 < prio(L)=5, M PREEMPTS L!
Tick 15..1515: M hogs the CPU for 1500 ms. L cannot run to unlock M1,
               so H (priority 1!) STARVES behind M (priority 3)!
```

#### How Priority Inheritance Fixes It
When **H** blocks on `M1` owned by **L**, the kernel temporarily **boosts** `L->priority` to `H->priority` (`5 → 1`):

```
WITH PRIORITY INHERITANCE:
Tick 0:   L locks Mutex M1 (prio = 5).
Tick 10:  H wakes, calls mutex_lock(&M1) → blocks. L is boosted 5 → 1!
Tick 15:  M wakes (prio 3) — CANNOT preempt L because L is now prio 1!
Tick 50:  L finishes critical section, unlocks M1.
          L's priority restores 1 → 5; ownership passes to H.
          H immediately runs! M runs only AFTER H finishes.
```

#### Transitive Priority Inheritance (`A → B → C` Chain)
What if **C** holds `M1`, **B** holds `M2` and waits on `M1`, and **A** (highest) waits on `M2`?

```
A (prio 1) ──waits on M2──► B (base 3, boosted to 1) ──waits on M1──► C (base 5, boosted to 1)
```

If we only boosted `B` (one hop), `C` would stay at priority `3`, and a task at priority `2` could still preempt `C` and starve `A`!
So whenever a task `T` is boosted while `T->waiting_mutex != NULL`, we **walk the `waiting_mutex → owner` chain** and boost every ancestor up to `A`'s priority.

And when a task unlocks a mutex (or a waiter times out on a mutex), we cannot blindly reset `owner->priority = owner->base_priority` — what if `owner` holds **two** mutexes (`M1` and `M2`) and another high-priority task is still waiting on `M2`?
To handle this cleanly, every `tcb_t` keeps a `held_mutexes` list. On unlock or timeout, `owner`'s priority is recalculated as:

$$\text{new\_prio} = \min\Big(\text{base\_priority},\; \min_{\substack{m \in \text{held\_mutexes} \\ w \in m.\text{wait\_list}}} w.\text{priority}\Big)$$

*(Remember: numerically smaller = higher priority in our RTOS!)*

---

### 5. Why Blocking from an ISR is Forbidden

An interrupt handler (SysTick, UART0, etc.) runs on the **MSP** (Main Stack Pointer), **not** inside a task's TCB/PSP. There is no `g_current_task` to suspend and switch away from — if an ISR called `port_yield()` and tried to remove itself from `ready_lists`, it would corrupt whichever arbitrary task happened to be interrupted!

Therefore:
- Every blocking API (`sem_take`, `sem_give`, `mutex_lock`, `mutex_unlock`, `queue_send`, `queue_recv`) checks `port_in_isr()` first and immediately returns `RTOS_ERR_ISR` if called from Handler mode.
- Interrupt handlers must call the non-blocking `_from_isr` variants (`sem_give_from_isr`, `sem_take_from_isr`, `queue_send_from_isr`, `queue_recv_from_isr`).

---

## Step 1 — Define Unified Error Codes (`kernel/rtos_err.h`)

Create `kernel/rtos_err.h`. Having explicit error codes makes every failure mode testable (both in QEMU and in Milestone 7's negative tests).

```c
#ifndef RTOS_ERR_H
#define RTOS_ERR_H

#include <stdint.h>

/* Special timeout values */
#define RTOS_NO_WAIT      0u
#define RTOS_WAIT_FOREVER 0xFFFFFFFFu

typedef enum {
    RTOS_OK           =  0,  /* Operation succeeded                       */
    RTOS_ERR_TIMEOUT  = -1,  /* Timed out (or unavailable with NO_WAIT)   */
    RTOS_ERR_INVALID  = -2,  /* NULL pointer or invalid argument          */
    RTOS_ERR_ISR      = -3,  /* Illegal call from interrupt context       */
    RTOS_ERR_NOT_OWNER= -4,  /* Mutex unlock attempted by non-owner task  */
    RTOS_ERR_DEADLOCK = -5,  /* Task attempted to re-lock mutex it owns   */
    RTOS_ERR_FULL     = -6,  /* Queue or semaphore at maximum capacity    */
    RTOS_ERR_EMPTY    = -7,  /* Queue or semaphore empty in _from_isr     */
} rtos_err_t;

#endif /* RTOS_ERR_H */
```

---

## Step 2 — Add ISR Detection to `arch/cortex-m/port.h`

Remember the Golden Rule from [context.md](file:///c:/git/Qemu_RTOS/context.md): **architecture-specific instructions stay in `arch/`**, so `kernel/` remains host-compilable.

In Cortex-M3, the **IPSR** (Interrupt Program Status Register) holds the active exception number (`0` in Thread mode, `> 0` inside any ISR or system exception).

Add `port_in_isr()` to [arch/cortex-m/port.h](file:///c:/git/Qemu_RTOS/arch/cortex-m/port.h):

```c
/*
 * Returns 1 if executing inside an interrupt/exception handler (Handler mode),
 * or 0 if executing in normal Thread mode.
 *
 * IPSR[8:0] is 0 in Thread mode and non-zero (exception number) in Handler mode.
 */
static inline int port_in_isr(void)
{
    uint32_t ipsr;
    __asm volatile (
        "MRS %0, ipsr \n"
        : "=r"(ipsr)
    );
    return (ipsr & 0x1FFu) != 0u;
}
```

> [!NOTE]
> When writing host unit tests later, your host stub header simply defines `static inline int port_in_isr(void) { return fake_in_isr; }`, allowing you to test `RTOS_ERR_ISR` paths on your PC without ARM hardware!

---

## Step 3 — Extend the TCB (`kernel/task.h` and `kernel/task.c`)

### 3.1 — Update `kernel/task.h`

Add the synchronization fields to `tcb_t`. Keep `sp` at offset 0!

```c
#ifndef TASK_H
#define TASK_H

#include "list.h"
#include <stdint.h>

/* Default time slice in ticks for round-robin among equal-priority tasks */
#define DEFAULT_TIME_SLICE 5
/* Number of fixed priority levels (0 = highest, 7 = lowest) */
#define NUM_PRIORITIES 8

typedef enum {
    TASK_READY     = 0,
    TASK_RUNNING   = 1,
    TASK_BLOCKED   = 2,
    TASK_DELAYED   = 3,
    TASK_SUSPENDED = 4,
} task_state_t;

/* Forward declaration — mutex_t is defined in mutex.h */
struct mutex;

typedef struct task_tcb {
    uint32_t       *sp;                /* MUST be first — PendSV uses offset 0       */
    task_state_t    state;
    uint8_t         priority;          /* current (possibly inherited) priority      */
    uint8_t         base_priority;     /* original assigned priority                 */
    uint8_t         time_slice;        /* remaining ticks in current slice           */
    uint8_t         time_slice_reload; /* configured time slice length               */
    uint32_t        delay;             /* (legacy — kept for compatibility)          */
    uint32_t        wake_tick;         /* tick at which a delayed/timed task wakes   */
    list_node_t     ready_node;        /* node in ready_lists[prio] OR delay_list    */

    /* --- Milestone 4: Synchronization & Priority Inheritance --- */
    list_node_t     wait_node;         /* node in a semaphore/mutex/queue wait_list  */
    list_node_t    *wait_list;         /* wait_list sentinel currently blocked on    */
    struct mutex   *waiting_mutex;     /* mutex blocked on (for transitive PI walk)  */
    list_node_t     held_mutexes;      /* sentinel list of mutexes owned by task     */
    void           *wait_data;         /* message buffer pointer for queue handoff   */
    volatile int32_t wait_status;      /* rtos_err_t result set before unblocking    */
    void          (*wait_timeout_cb)(struct task_tcb *task); /* mutex timeout hook  */

    const char     *name;
    uint32_t       *stack_base;
    uint32_t        stack_size;
} tcb_t;

/* Create a task. stack[] is owned by the caller (static allocation). */
void task_create(tcb_t *tcb, void (*entry)(void *arg), void *arg,
                 uint32_t *stack, uint32_t stack_size,
                 uint8_t priority, uint8_t time_slice, const char *name);

/* Cooperative yield — sets PENDSVSET then returns. */
void task_yield(void);

/* Delay the calling task for 'ticks' SysTick periods. */
void task_delay(uint32_t ticks);

/* Current running task pointer — set by the scheduler. */
extern tcb_t *g_current_task;

#endif /* TASK_H */
```

### 3.2 — Update `task_create()` in `kernel/task.c`

Initialize every new synchronization field inside `task_create()`:

```c
    /* Initialise list nodes to safe self-linked state */
    list_init(&tcb->ready_node);
    list_init(&tcb->wait_node);
    list_init(&tcb->held_mutexes);

    tcb->wait_list       = NULL;
    tcb->waiting_mutex   = NULL;
    tcb->wait_data       = NULL;
    tcb->wait_status     = 0;
    tcb->wait_timeout_cb = NULL;
```

> [!WARNING]
> Forgetting `list_init(&tcb->wait_node)` or `list_init(&tcb->held_mutexes)` will cause a HardFault the first time a task blocks or unlocks a mutex!

---

## Step 4 — Extend the Scheduler (`kernel/sched.h` and `kernel/sched.c`)

Synchronization primitives should never reach directly into `ready_lists[]`, `ready_bitmap`, or `delay_list`. Instead, the scheduler exposes four clean internal primitives.

### 4.1 — Update `kernel/sched.h`

Add these declarations to [kernel/sched.h](file:///c:/git/Qemu_RTOS/kernel/sched.h):

```c
/* Insert 'task' into 'wait_list' ordered by priority (lower number = head).
 * Equal-priority tasks are placed FIFO (after existing equal-priority tasks). */
void sched_wait_list_insert(list_node_t *wait_list, tcb_t *task);

/* Block g_current_task on 'wait_list' with an optional timeout in ticks
 * (use RTOS_WAIT_FOREVER for no timeout; caller handles timeout == 0).
 * Caller is responsible for calling port_yield() before leaving its critical section. */
void sched_block_current(list_node_t *wait_list, uint32_t timeout_ticks);

/* Unblock 'task' from any wait_list and delay_list, place it back on its
 * ready list, and trigger PendSV if it outranks g_current_task. */
void sched_unblock_task(tcb_t *task);

/* Change 'task->priority' to 'new_prio' safely across ready/running/blocked/delayed
 * states, updating ready_bitmap, ready_lists, or wait_list ordering as needed. */
void sched_set_priority(tcb_t *task, uint8_t new_prio);
```

### 4.2 — Implement the Helpers in `kernel/sched.c`

Include `"rtos_err.h"` at the top of [kernel/sched.c](file:///c:/git/Qemu_RTOS/kernel/sched.c).

#### A. Priority-Ordered Wait-List Insertion

```c
void sched_wait_list_insert(list_node_t *wait_list, tcb_t *task)
{
    list_node_t *curr = wait_list->next;
    while (curr != wait_list) {
        tcb_t *other = CONTAINER_OF(curr, tcb_t, wait_node);
        /* Lower numerical priority = higher urgency.
         * Using '<' ensures FIFO order among equal-priority waiters. */
        if (task->priority < other->priority) {
            break;
        }
        curr = curr->next;
    }

    /* Insert task->wait_node immediately before curr */
    task->wait_node.next = curr;
    task->wait_node.prev = curr->prev;
    curr->prev->next     = &task->wait_node;
    curr->prev           = &task->wait_node;
}
```

#### B. Blocking and Unblocking

```c
void sched_block_current(list_node_t *wait_list, uint32_t timeout_ticks)
{
    /*
     * CRITICAL SECTION: atomically removes current task from ready_lists[],
     * updates ready_bitmap, places it on wait_list, and optionally adds it
     * to delay_list so SysTick cannot wake/miss it mid-transition.
     */
    uint32_t key = port_enter_critical();
    tcb_t *curr = g_current_task;

    /* Remove from ready list */
    list_remove(&curr->ready_node);
    if (list_is_empty(&ready_lists[curr->priority])) {
        ready_bitmap &= ~(1u << curr->priority);
    }

    curr->state       = TASK_BLOCKED;
    curr->wait_list   = wait_list;
    curr->wait_status = RTOS_ERR_TIMEOUT; /* overwritten with RTOS_OK on normal wake */

    /* Insert into primitive's priority-ordered wait list */
    sched_wait_list_insert(wait_list, curr);

    /* Register on delay_list if finite timeout requested */
    if (timeout_ticks != RTOS_WAIT_FOREVER) {
        curr->wake_tick = systick_get_ticks() + timeout_ticks;
        list_append(&delay_list, &curr->ready_node);
    }

    port_exit_critical(key);
}

void sched_unblock_task(tcb_t *task)
{
    /*
     * CRITICAL SECTION: removes task from delay_list and wait_list,
     * places it back on ready_lists[], and checks preemption.
     */
    uint32_t key = port_enter_critical();

    /* Remove from delay_list (no-op if self-linked from RTOS_WAIT_FOREVER) */
    list_remove(&task->ready_node);

    /* Remove from primitive wait_list (no-op if caller already popped it) */
    list_remove(&task->wait_node);
    task->wait_list       = NULL;
    task->wait_timeout_cb = NULL;

    /* Place back on ready list */
    task->state      = TASK_READY;
    task->time_slice = task->time_slice_reload;
    list_append(&ready_lists[task->priority], &task->ready_node);
    ready_bitmap |= (1u << task->priority);

    /* Preempt current task if the woken task has higher priority */
    if (g_current_task != NULL && task->priority < g_current_task->priority) {
        port_yield();
    }

    port_exit_critical(key);
}
```

> [!IMPORTANT]
> Look closely at why `port_yield()` inside a critical section works on Cortex-M3:
> `port_yield()` sets `ICSR.PENDSVSET = 1`, while `PRIMASK = 1` keeps PendSV masked until `port_exit_critical(key)` restores `PRIMASK = 0`. The exact cycle `PRIMASK` becomes `0`, the CPU vectors into `PendSV_Handler` and switches tasks!
> **Rule:** Never call a blocking primitive (`sem_take`, `mutex_lock`, `queue_send`, `queue_recv`) while *user* code is already inside a `port_enter_critical()` block.

#### C. Changing Priority Safely (`sched_set_priority`)

Remember how [kernel/sched.c](file:///c:/git/Qemu_RTOS/kernel/sched.c) works: both `TASK_READY` and `TASK_RUNNING` tasks have their `ready_node` inside `ready_lists[task->priority]`, whereas `TASK_DELAYED` and `TASK_BLOCKED` tasks do **not**.

```c
void sched_set_priority(tcb_t *task, uint8_t new_prio)
{
    /*
     * CRITICAL SECTION: protects ready_lists[], ready_bitmap, and
     * wait_list ordering during priority inheritance boost/restore.
     */
    uint32_t key = port_enter_critical();

    if (task->priority == new_prio) {
        port_exit_critical(key);
        return;
    }

    if (task->state == TASK_READY || task->state == TASK_RUNNING) {
        /* Move between per-priority ready lists */
        list_remove(&task->ready_node);
        if (list_is_empty(&ready_lists[task->priority])) {
            ready_bitmap &= ~(1u << task->priority);
        }

        task->priority = new_prio;

        if (task->state == TASK_RUNNING) {
            list_prepend(&ready_lists[new_prio], &task->ready_node);
        } else {
            list_append(&ready_lists[new_prio], &task->ready_node);
        }
        ready_bitmap |= (1u << new_prio);
    } else {
        /* TASK_DELAYED or TASK_BLOCKED: ready_node is not in ready_lists */
        task->priority = new_prio;

        /* If blocked on a priority-ordered wait_list, reposition it */
        if (task->state == TASK_BLOCKED && task->wait_list != NULL) {
            list_remove(&task->wait_node);
            sched_wait_list_insert(task->wait_list, task);
        }
    }

    /* If highest ready priority now outranks current task (e.g., current task
     * just dropped its boosted priority, or a ready task got boosted), yield. */
    if (g_current_task != NULL) {
        uint8_t highest = find_highest_priority();
        if (highest < g_current_task->priority) {
            port_yield();
        }
    }

    port_exit_critical(key);
}
```

#### D. Update `sched_tick()` for Blocked-Task Timeouts

Modify the `while (node != &delay_list)` loop inside `sched_tick()` in [kernel/sched.c](file:///c:/git/Qemu_RTOS/kernel/sched.c):

```c
        if (tick_reached(now, task->wake_tick)) {
            /* Remove from delay list */
            list_remove(node);

            if (task->state == TASK_BLOCKED) {
                /* Timed out while blocked on a semaphore, mutex, or queue */
                list_remove(&task->wait_node);
                task->wait_list   = NULL;
                task->wait_data   = NULL;
                task->wait_status = RTOS_ERR_TIMEOUT;

                if (task->wait_timeout_cb != NULL) {
                    task->wait_timeout_cb(task);
                    task->wait_timeout_cb = NULL;
                }
            }

            /* Put back on its ready list */
            task->state      = TASK_READY;
            task->time_slice = task->time_slice_reload;
            if (g_current_task != NULL && task->priority < g_current_task->priority) {
                need_preempt = true;
            }
            list_append(&ready_lists[task->priority], &task->ready_node);
            ready_bitmap |= (1u << task->priority);
        }
```

Notice the `g_current_task != NULL` guard before `g_current_task->priority` — good defensive hygiene!

---

## Step 5 — Implement Counting Semaphore (`kernel/sem.h` and `kernel/sem.c`)

### 5.1 — Create `kernel/sem.h`

```c
#ifndef SEM_H
#define SEM_H

#include "list.h"
#include "rtos_err.h"
#include <stdint.h>

typedef struct {
    uint32_t    count;
    uint32_t    max_count;
    list_node_t wait_list; /* priority-ordered list of blocked tasks */
} sem_t;

/* Initialise a counting semaphore with initial_count <= max_count (max_count > 0). */
rtos_err_t sem_init(sem_t *sem, uint32_t initial_count, uint32_t max_count);

/* Task context: decrement count or block up to timeout_ticks (0 = NO_WAIT,
 * RTOS_WAIT_FOREVER = infinite). Returns RTOS_ERR_ISR if called from an ISR. */
rtos_err_t sem_take(sem_t *sem, uint32_t timeout_ticks);

/* Task context: increment count or directly hand off to highest-priority waiter.
 * Returns RTOS_ERR_ISR if called from an ISR. */
rtos_err_t sem_give(sem_t *sem);

/* ISR-safe non-blocking variants. */
rtos_err_t sem_take_from_isr(sem_t *sem);
rtos_err_t sem_give_from_isr(sem_t *sem);

#endif /* SEM_H */
```

### 5.2 — Create `kernel/sem.c`

Notice how `sem_give()` and `sem_give_from_isr()` share one internal helper `sem_give_internal()` so we never duplicate logic!

```c
#include "sem.h"
#include "port.h"
#include "sched.h"
#include "task.h"
#include <stddef.h>

static rtos_err_t sem_give_internal(sem_t *sem)
{
    /*
     * CRITICAL SECTION: protects sem->count and sem->wait_list against
     * concurrent task and ISR calls.
     */
    uint32_t key = port_enter_critical();

    if (!list_is_empty(&sem->wait_list)) {
        /* Direct handoff to highest-priority waiter (head of wait_list).
         * Do NOT increment sem->count — token transfers directly to waiter. */
        tcb_t *waiter = CONTAINER_OF(list_head(&sem->wait_list), tcb_t, wait_node);
        waiter->wait_status = RTOS_OK;
        sched_unblock_task(waiter);
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (sem->count >= sem->max_count) {
        port_exit_critical(key);
        return RTOS_ERR_FULL;
    }

    sem->count++;
    port_exit_critical(key);
    return RTOS_OK;
}

rtos_err_t sem_init(sem_t *sem, uint32_t initial_count, uint32_t max_count)
{
    if (sem == NULL || max_count == 0u || initial_count > max_count) {
        return RTOS_ERR_INVALID;
    }

    sem->count     = initial_count;
    sem->max_count = max_count;
    list_init(&sem->wait_list);
    return RTOS_OK;
}

rtos_err_t sem_take(sem_t *sem, uint32_t timeout_ticks)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: atomically checks sem->count and, if zero,
     * moves g_current_task onto wait_list before an ISR can give.
     */
    uint32_t key = port_enter_critical();

    if (sem->count > 0u) {
        sem->count--;
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    sched_block_current(&sem->wait_list, timeout_ticks);
    port_yield();
    port_exit_critical(key);

    /* Resumes here after PendSV switches back to this task */
    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t sem_give(sem_t *sem)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }
    return sem_give_internal(sem);
}

rtos_err_t sem_take_from_isr(sem_t *sem)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }

    uint32_t key = port_enter_critical();
    if (sem->count > 0u) {
        sem->count--;
        port_exit_critical(key);
        return RTOS_OK;
    }
    port_exit_critical(key);
    return RTOS_ERR_EMPTY;
}

rtos_err_t sem_give_from_isr(sem_t *sem)
{
    if (sem == NULL) {
        return RTOS_ERR_INVALID;
    }
    return sem_give_internal(sem);
}
```

---

## Step 6 — Implement Mutex with Transitive Priority Inheritance (`kernel/mutex.h` and `kernel/mutex.c`)

### 6.1 — Create `kernel/mutex.h`

We include an `inherit_prio` flag (`1` for production/PI enabled, `0` to demonstrate priority inversion in the Milestone 4 acceptance demo).

```c
#ifndef MUTEX_H
#define MUTEX_H

#include "list.h"
#include "rtos_err.h"
#include "task.h"
#include <stdint.h>

typedef struct mutex {
    tcb_t      *owner;        /* Task currently holding the mutex, or NULL  */
    list_node_t wait_list;    /* Priority-ordered list of blocked tasks     */
    list_node_t held_node;    /* Link inside owner->held_mutexes            */
    uint8_t     inherit_prio; /* 1 = priority inheritance enabled, 0 = off  */
} mutex_t;

/* Initialise mutex with priority inheritance enabled (standard mode). */
rtos_err_t mutex_init(mutex_t *m);

/* Initialise mutex with configurable priority inheritance (1 = on, 0 = off).
 * Use inherit_prio = 0 only for priority-inversion comparison demos. */
rtos_err_t mutex_init_ex(mutex_t *m, uint8_t inherit_prio);

/* Lock the mutex (blocking up to timeout_ticks if held by another task).
 * Non-recursive: returns RTOS_ERR_DEADLOCK if g_current_task already owns it.
 * Returns RTOS_ERR_ISR if called from interrupt context. */
rtos_err_t mutex_lock(mutex_t *m, uint32_t timeout_ticks);

/* Unlock the mutex. Only the owning task may unlock (else RTOS_ERR_NOT_OWNER).
 * Restores owner's priority and transfers ownership to highest-priority waiter. */
rtos_err_t mutex_unlock(mutex_t *m);

#endif /* MUTEX_H */
```

### 6.2 — Create `kernel/mutex.c`

Study the two chain helpers carefully:
1. **`mutex_boost_chain()`** — called in `mutex_lock()` when `curr` blocks on `m`: walks `curr_m = m → owner → owner->waiting_mutex → ...` up to `MAX_TASKS` hops, boosting any owner whose priority is lower (larger number) than `boost_prio`.
2. **`mutex_recalc_chain()`** — called in `mutex_unlock()` and `mutex_timeout_cleanup()`: recalculates `task`'s priority from `task->base_priority` and all its `task->held_mutexes`, then propagates upward if `task` itself is blocked waiting on another mutex!

```c
#include "mutex.h"
#include "port.h"
#include "sched.h"
#include <stddef.h>

/*
 * Walk the dependency chain (waiter -> mutex -> owner -> waiting_mutex -> ...)
 * and boost priorities transitively (handles A -> B -> C chains).
 * Bounded by MAX_TASKS so even a user-created deadlock cycle cannot hang.
 *
 * Caller MUST hold critical section.
 */
static void mutex_boost_chain(mutex_t *start_mutex, uint8_t boost_prio)
{
    mutex_t *curr_m = start_mutex;
    for (int depth = 0; depth < MAX_TASKS && curr_m != NULL; depth++) {
        if (!curr_m->inherit_prio) {
            break;
        }
        tcb_t *owner = curr_m->owner;
        if (owner == NULL || owner->priority <= boost_prio) {
            break; /* Owner already has equal or higher urgency */
        }

        sched_set_priority(owner, boost_prio);

        /* Continue transitively if owner is itself blocked on another mutex */
        curr_m = owner->waiting_mutex;
    }
}

/*
 * Recalculate 'task' priority from its base_priority and the highest-priority
 * waiter across all mutexes it currently holds. If 'task' is blocked on another
 * mutex, propagate the recalculation up that chain as well.
 *
 * Caller MUST hold critical section.
 */
static void mutex_recalc_chain(tcb_t *task)
{
    for (int depth = 0; depth < MAX_TASKS && task != NULL; depth++) {
        uint8_t best_prio = task->base_priority;

        list_node_t *node = task->held_mutexes.next;
        while (node != &task->held_mutexes) {
            mutex_t *hm = CONTAINER_OF(node, mutex_t, held_node);
            if (hm->inherit_prio && !list_is_empty(&hm->wait_list)) {
                tcb_t *top = CONTAINER_OF(list_head(&hm->wait_list), tcb_t, wait_node);
                if (top->priority < best_prio) {
                    best_prio = top->priority;
                }
            }
            node = node->next;
        }

        if (best_prio == task->priority) {
            break; /* No change — rest of chain is already consistent */
        }

        sched_set_priority(task, best_prio);

        if (task->waiting_mutex != NULL && task->waiting_mutex->inherit_prio) {
            task = task->waiting_mutex->owner;
        } else {
            break;
        }
    }
}

/* Hook invoked by sched_tick() if a task times out while waiting on a mutex */
static void mutex_timeout_cleanup(tcb_t *task)
{
    mutex_t *m = task->waiting_mutex;
    task->waiting_mutex = NULL;
    if (m != NULL && m->owner != NULL) {
        mutex_recalc_chain(m->owner);
    }
}

rtos_err_t mutex_init(mutex_t *m)
{
    return mutex_init_ex(m, 1u);
}

rtos_err_t mutex_init_ex(mutex_t *m, uint8_t inherit_prio)
{
    if (m == NULL) {
        return RTOS_ERR_INVALID;
    }

    m->owner        = NULL;
    m->inherit_prio = inherit_prio ? 1u : 0u;
    list_init(&m->wait_list);
    list_init(&m->held_node);
    return RTOS_OK;
}

rtos_err_t mutex_lock(mutex_t *m, uint32_t timeout_ticks)
{
    if (m == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: protects m->owner, m->wait_list, held_mutexes,
     * and priority inheritance chain updates.
     */
    uint32_t key = port_enter_critical();

    if (m->owner == g_current_task) {
        port_exit_critical(key);
        return RTOS_ERR_DEADLOCK;
    }

    if (m->owner == NULL) {
        /* Mutex is free — acquire immediately */
        m->owner = g_current_task;
        list_append(&g_current_task->held_mutexes, &m->held_node);
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    /* Mutex is held by another task — block and apply priority inheritance */
    g_current_task->waiting_mutex   = m;
    g_current_task->wait_timeout_cb = mutex_timeout_cleanup;
    sched_block_current(&m->wait_list, timeout_ticks);

    mutex_boost_chain(m, g_current_task->priority);

    port_yield();
    port_exit_critical(key);

    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t mutex_unlock(mutex_t *m)
{
    if (m == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: verifies ownership, restores owner's priority,
     * and hands ownership directly to highest-priority waiter.
     */
    uint32_t key = port_enter_critical();

    if (m->owner != g_current_task) {
        port_exit_critical(key);
        return RTOS_ERR_NOT_OWNER;
    }

    /* Detach mutex from current owner and restore its priority */
    list_remove(&m->held_node);
    mutex_recalc_chain(g_current_task);

    if (list_is_empty(&m->wait_list)) {
        m->owner = NULL;
    } else {
        /* Direct ownership handoff to highest-priority waiter */
        tcb_t *waiter = CONTAINER_OF(list_head(&m->wait_list), tcb_t, wait_node);
        waiter->waiting_mutex = NULL;
        waiter->wait_status   = RTOS_OK;

        m->owner = waiter;
        list_append(&waiter->held_mutexes, &m->held_node);

        sched_unblock_task(waiter);
    }

    port_exit_critical(key);
    return RTOS_OK;
}
```

---

## Step 7 — Implement Fixed-Size Message Queue (`kernel/queue.h` and `kernel/queue.c`)

### 7.1 — Design Notes
- **Static storage**: Caller passes a pre-allocated buffer (`storage`) of `capacity * item_size` bytes. No `malloc`.
- **Copy semantics**: `queue_send()` copies `item_size` bytes *into* the queue (or directly into a waiting receiver's buffer); `queue_recv()` copies `item_size` bytes *out* into the caller's buffer. Note that because [CMakeLists.txt](file:///c:/git/Qemu_RTOS/CMakeLists.txt) passes `-nostdlib -fno-builtin`, we use an explicit `copy_bytes()` helper instead of relying on libc `memcpy`.
- **Dual wait lists**: `send_wait_list` (tasks waiting for space when full) and `recv_wait_list` (tasks waiting for data when empty), both priority-ordered.

### 7.2 — Create `kernel/queue.h`

```c
#ifndef QUEUE_H
#define QUEUE_H

#include "list.h"
#include "rtos_err.h"
#include <stdint.h>

typedef struct {
    uint8_t    *storage;        /* Caller-owned buffer: capacity * item_size bytes */
    uint32_t    item_size;      /* Size of one message in bytes                    */
    uint32_t    capacity;       /* Maximum number of messages in buffer            */
    uint32_t    head;           /* Next read slot index                            */
    uint32_t    tail;           /* Next write slot index                           */
    uint32_t    count;          /* Current number of buffered messages             */
    list_node_t send_wait_list; /* Tasks blocked waiting to send (when full)       */
    list_node_t recv_wait_list; /* Tasks blocked waiting to receive (when empty)   */
} queue_t;

/* Initialise a static queue. storage must hold at least (item_size * capacity) bytes. */
rtos_err_t queue_init(queue_t *q, void *storage, uint32_t item_size, uint32_t capacity);

/* Task context: send a copy of 'item' (blocking up to timeout_ticks if full). */
rtos_err_t queue_send(queue_t *q, const void *item, uint32_t timeout_ticks);

/* Task context: receive a copy into 'item' (blocking up to timeout_ticks if empty). */
rtos_err_t queue_recv(queue_t *q, void *item, uint32_t timeout_ticks);

/* ISR-safe non-blocking variants (return RTOS_ERR_FULL / RTOS_ERR_EMPTY instead of blocking). */
rtos_err_t queue_send_from_isr(queue_t *q, const void *item);
rtos_err_t queue_recv_from_isr(queue_t *q, void *item);

/* Query current occupancy (thread-safe snapshot). */
uint32_t queue_count(const queue_t *q);

#endif /* QUEUE_H */
```

### 7.3 — Create `kernel/queue.c`

```c
#include "queue.h"
#include "port.h"
#include "sched.h"
#include "task.h"
#include <stddef.h>

/* Explicit byte copy — avoids libc memcpy dependency under -nostdlib -fno-builtin */
static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0u; i < len; i++) {
        dst[i] = src[i];
    }
}

static rtos_err_t queue_try_send_locked(queue_t *q, const void *item)
{
    /* Fast path 1: a receiver is already waiting (queue is guaranteed empty) */
    if (!list_is_empty(&q->recv_wait_list)) {
        tcb_t *receiver = CONTAINER_OF(list_head(&q->recv_wait_list), tcb_t, wait_node);
        copy_bytes((uint8_t *)receiver->wait_data, (const uint8_t *)item, q->item_size);
        receiver->wait_data   = NULL;
        receiver->wait_status = RTOS_OK;
        sched_unblock_task(receiver);
        return RTOS_OK;
    }

    /* Fast path 2: space available in ring buffer */
    if (q->count < q->capacity) {
        uint8_t *slot = q->storage + (q->tail * q->item_size);
        copy_bytes(slot, (const uint8_t *)item, q->item_size);
        q->tail = (q->tail + 1u) % q->capacity;
        q->count++;
        return RTOS_OK;
    }

    return RTOS_ERR_FULL;
}

static rtos_err_t queue_try_recv_locked(queue_t *q, void *item)
{
    if (q->count == 0u) {
        return RTOS_ERR_EMPTY;
    }

    /* Copy oldest item out of ring buffer */
    const uint8_t *slot = q->storage + (q->head * q->item_size);
    copy_bytes((uint8_t *)item, slot, q->item_size);
    q->head = (q->head + 1u) % q->capacity;
    q->count--;

    /* If a sender was blocked waiting for space, absorb its item into the freed slot */
    if (!list_is_empty(&q->send_wait_list)) {
        tcb_t *sender = CONTAINER_OF(list_head(&q->send_wait_list), tcb_t, wait_node);
        uint8_t *free_slot = q->storage + (q->tail * q->item_size);
        copy_bytes(free_slot, (const uint8_t *)sender->wait_data, q->item_size);
        q->tail = (q->tail + 1u) % q->capacity;
        q->count++;

        sender->wait_data   = NULL;
        sender->wait_status = RTOS_OK;
        sched_unblock_task(sender);
    }

    return RTOS_OK;
}

rtos_err_t queue_init(queue_t *q, void *storage, uint32_t item_size, uint32_t capacity)
{
    if (q == NULL || storage == NULL || item_size == 0u || capacity == 0u) {
        return RTOS_ERR_INVALID;
    }

    q->storage   = (uint8_t *)storage;
    q->item_size = item_size;
    q->capacity  = capacity;
    q->head      = 0u;
    q->tail      = 0u;
    q->count     = 0u;
    list_init(&q->send_wait_list);
    list_init(&q->recv_wait_list);
    return RTOS_OK;
}

rtos_err_t queue_send(queue_t *q, const void *item, uint32_t timeout_ticks)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: protects ring buffer indices, count, and wait lists.
     */
    uint32_t key = port_enter_critical();

    rtos_err_t err = queue_try_send_locked(q, item);
    if (err == RTOS_OK) {
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    /* Queue is full — save source pointer and block on send_wait_list */
    g_current_task->wait_data = (void *)item;
    sched_block_current(&q->send_wait_list, timeout_ticks);
    port_yield();
    port_exit_critical(key);

    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t queue_recv(queue_t *q, void *item, uint32_t timeout_ticks)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }
    if (port_in_isr()) {
        return RTOS_ERR_ISR;
    }

    /*
     * CRITICAL SECTION: protects ring buffer indices, count, and wait lists.
     */
    uint32_t key = port_enter_critical();

    rtos_err_t err = queue_try_recv_locked(q, item);
    if (err == RTOS_OK) {
        port_exit_critical(key);
        return RTOS_OK;
    }

    if (timeout_ticks == RTOS_NO_WAIT) {
        port_exit_critical(key);
        return RTOS_ERR_TIMEOUT;
    }

    /* Queue is empty — save destination pointer and block on recv_wait_list */
    g_current_task->wait_data = item;
    sched_block_current(&q->recv_wait_list, timeout_ticks);
    port_yield();
    port_exit_critical(key);

    return (rtos_err_t)g_current_task->wait_status;
}

rtos_err_t queue_send_from_isr(queue_t *q, const void *item)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }

    uint32_t key = port_enter_critical();
    rtos_err_t err = queue_try_send_locked(q, item);
    port_exit_critical(key);
    return err;
}

rtos_err_t queue_recv_from_isr(queue_t *q, void *item)
{
    if (q == NULL || item == NULL) {
        return RTOS_ERR_INVALID;
    }

    uint32_t key = port_enter_critical();
    rtos_err_t err = queue_try_recv_locked(q, item);
    port_exit_critical(key);
    return err;
}

uint32_t queue_count(const queue_t *q)
{
    if (q == NULL) {
        return 0u;
    }
    uint32_t key = port_enter_critical();
    uint32_t c = q->count;
    port_exit_critical(key);
    return c;
}
```

> [!TIP]
> Check the symmetry between `queue_try_send_locked()` and `queue_try_recv_locked()`:
> - `queue_try_send_locked()` is called by **both** `queue_send()` and `queue_send_from_isr()`.
> - `queue_try_recv_locked()` is called by **both** `queue_recv()` and `queue_recv_from_isr()`.
> One shared implementation means zero duplicated ring-buffer math!

---

## Step 8 — Update `CMakeLists.txt`

Add `kernel/list.c` (if not already present — check your current `CMakeLists.txt`), `kernel/sem.c`, `kernel/mutex.c`, and `kernel/queue.c` to `SOURCES` in [CMakeLists.txt](file:///c:/git/Qemu_RTOS/CMakeLists.txt):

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
    kernel/sem.c
    kernel/mutex.c
    kernel/queue.c
    main.c
)
```

---

## Step 9 — Write the Acceptance Demos in `main.c`

Your `main.c` should verify **all five** acceptance scenarios cleanly in one QEMU run (using a coordinator task that runs phases sequentially so outputs don't collide):

1. **Phase 1 — Priority Inversion WITHOUT Inheritance (`inherit_prio = 0`)**:
   - `L` (prio 5) acquires mutex and runs 50 ms of busy CPU work.
   - `H` (prio 1) wakes at +10 ms and tries to lock the mutex → blocks.
   - `M` (prio 3) wakes at +15 ms and hogs the CPU for 400 ms (`busy_spin_ticks(400)`).
   - **Expected:** `M` preempts `L`; `H` is starved for ~400 ms!
2. **Phase 2 — Priority Inversion WITH Inheritance (`inherit_prio = 1`)**:
   - Exact same timings and workloads!
   - **Expected:** When `H` blocks at +10 ms, `L` is boosted from `5 → 1`, so `M` (prio 3) **cannot** preempt `L`. `L` finishes at ~50 ms, `H` runs immediately (wait ~40 ms instead of ~400 ms!), and `M` runs last.
3. **Phase 3 — Transitive Priority Inheritance (`A → B → C` chain)**:
   - `C` (prio 5) locks `M1`.
   - `B` (prio 3) locks `M2`, then tries to lock `M1` → boosts `C` to `3`.
   - `A` (prio 1) tries to lock `M2` → boosts `B` to `1` and **transitively** boosts `C` to `1`.
   - Spoiler `S` (prio 2) wakes while `C` is still working → **cannot** preempt `C` because `C` is boosted to `1` (`1 < 2`)!
4. **Phase 4 — Timeout & Negative Return Code Checks**:
   - Verifies `sem_take()` expires with `RTOS_ERR_TIMEOUT` after 25 ms, and non-owner `mutex_unlock()` returns `RTOS_ERR_NOT_OWNER`.
5. **Phase 5 — Bounded Producer/Consumer Queue Stress Test**:
   - Capacity-8 queue, Producer sends `200` messages (`seq = 0..199`, `checksum = seq ^ 0xA5A5A5A5u`) with periodic `task_delay` jitter to exercise both full-queue blocking and empty-queue blocking.
   - Consumer verifies all `200` messages arrive with zero loss, zero duplication, and matching checksums!

### Write `main.c`

> [!NOTE]
> Remember that [lib/kprintf.c](file:///c:/git/Qemu_RTOS/lib/kprintf.c) supports `%d`, `%u`, `%x`, `%X`, `%s`, `%c`, `%%` (do not use `%lu` or `%p`).

```c
#include "assert.h"
#include "kprintf.h"
#include "mutex.h"
#include "port.h"
#include "queue.h"
#include "sched.h"
#include "sem.h"
#include "systick.h"
#include "task.h"
#include "uart.h"
#include <stddef.h>
#include <stdint.h>

#define STACK_SIZE 1024

/* Stacks & TCBs */
static uint32_t stack_coord[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_l[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_m[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_h[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_c[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_b[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_s[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_a[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_prod[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_cons[STACK_SIZE / sizeof(uint32_t)];

static tcb_t tcb_coord;
static tcb_t tcb_l;
static tcb_t tcb_m;
static tcb_t tcb_h;
static tcb_t tcb_chain_c;
static tcb_t tcb_chain_b;
static tcb_t tcb_chain_s;
static tcb_t tcb_chain_a;
static tcb_t tcb_prod;
static tcb_t tcb_cons;

/* Synchronization objects */
static mutex_t g_demo_mutex;
static mutex_t g_chain_m1;
static mutex_t g_chain_m2;

/* Queue stress test storage */
#define Q_CAP   8u
#define Q_MSGS  200u

typedef struct {
    uint32_t seq;
    uint32_t checksum;
} test_msg_t;

static test_msg_t g_q_storage[Q_CAP];
static queue_t    g_msg_queue;

/* Busy-wait helper (consumes CPU without sleeping, unlike task_delay) */
static void busy_spin_ticks(uint32_t ticks)
{
    uint32_t start = systick_get_ticks();
    while ((uint32_t)(systick_get_ticks() - start) < ticks) {
        /* spin */
    }
}

/* ================================================================== */
/*  Phases 1 & 2: Priority Inversion Demo (L, M, H)                    */
/* ================================================================== */

static volatile uint32_t g_h_wait_ms = 0;

static sem_t g_start_l;
static sem_t g_start_m;
static sem_t g_start_h;
static sem_t g_done_all;

static void pi_worker_l(void *arg)
{
    (void)arg;
    for (;;) {
        sem_take(&g_start_l, RTOS_WAIT_FOREVER);

        kprintf("[L prio=%u] t=%u locking mutex\r\n",
                g_current_task->priority, systick_get_ticks());
        mutex_lock(&g_demo_mutex, RTOS_WAIT_FOREVER);

        kprintf("[L prio=%u] t=%u acquired mutex, working 50 ms...\r\n",
                g_current_task->priority, systick_get_ticks());
        busy_spin_ticks(50);

        kprintf("[L prio=%u] t=%u unlocking mutex\r\n",
                g_current_task->priority, systick_get_ticks());
        mutex_unlock(&g_demo_mutex);

        kprintf("[L prio=%u] t=%u unlocked (restored prio=%u)\r\n",
                g_current_task->priority, systick_get_ticks(),
                g_current_task->priority);
        sem_give(&g_done_all);
    }
}

static void pi_worker_m(void *arg)
{
    (void)arg;
    for (;;) {
        sem_take(&g_start_m, RTOS_WAIT_FOREVER);
        task_delay(15); /* wake after L holds mutex and H is blocked */

        kprintf("[M prio=%u] t=%u starting 400 ms CPU-bound work!\r\n",
                g_current_task->priority, systick_get_ticks());
        busy_spin_ticks(400);
        kprintf("[M prio=%u] t=%u finished CPU-bound work\r\n",
                g_current_task->priority, systick_get_ticks());
        sem_give(&g_done_all);
    }
}

static void pi_worker_h(void *arg)
{
    (void)arg;
    for (;;) {
        sem_take(&g_start_h, RTOS_WAIT_FOREVER);
        task_delay(10); /* wake while L holds mutex */

        uint32_t t_req = systick_get_ticks();
        kprintf("[H prio=%u] t=%u requesting mutex...\r\n",
                g_current_task->priority, t_req);
        mutex_lock(&g_demo_mutex, RTOS_WAIT_FOREVER);

        uint32_t t_got = systick_get_ticks();
        g_h_wait_ms = t_got - t_req;
        kprintf("[H prio=%u] t=%u GOT mutex! (waited %u ms)\r\n",
                g_current_task->priority, t_got, g_h_wait_ms);

        mutex_unlock(&g_demo_mutex);
        sem_give(&g_done_all);
    }
}

/* ================================================================== */
/*  Phase 3: Transitive Priority Inheritance (A -> B -> C + Spoiler S) */
/* ================================================================== */

static sem_t g_start_chain_c;
static sem_t g_start_chain_b;
static sem_t g_start_chain_s;
static sem_t g_start_chain_a;
static sem_t g_chain_done;

static void chain_worker_c(void *arg)
{
    (void)arg;
    sem_take(&g_start_chain_c, RTOS_WAIT_FOREVER);

    kprintf("[C prio=%u] t=%u locking M1\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_lock(&g_chain_m1, RTOS_WAIT_FOREVER);

    /* Work 60 ms: B blocks at +10ms (boosts C->3), A blocks at +20ms (boosts C->1),
     * Spoiler S (prio 2) wakes at +25ms and MUST NOT preempt C! */
    busy_spin_ticks(60);

    kprintf("[C prio=%u] t=%u unlocking M1 (should be boosted to prio=1!)\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_unlock(&g_chain_m1);

    kprintf("[C prio=%u] t=%u unlocked M1 (restored prio=%u)\r\n",
            g_current_task->priority, systick_get_ticks(),
            g_current_task->priority);
    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

static void chain_worker_b(void *arg)
{
    (void)arg;
    sem_take(&g_start_chain_b, RTOS_WAIT_FOREVER);
    task_delay(10); /* wake while C holds M1 */

    kprintf("[B prio=%u] t=%u locking M2, then requesting M1...\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_lock(&g_chain_m2, RTOS_WAIT_FOREVER);
    mutex_lock(&g_chain_m1, RTOS_WAIT_FOREVER);

    kprintf("[B prio=%u] t=%u GOT M1, unlocking M1 & M2\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_unlock(&g_chain_m1);
    mutex_unlock(&g_chain_m2);

    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

static void chain_worker_a(void *arg)
{
    (void)arg;
    sem_take(&g_start_chain_a, RTOS_WAIT_FOREVER);
    task_delay(20); /* wake while B holds M2 and waits on M1 */

    kprintf("[A prio=%u] t=%u requesting M2 (triggers A->B->C boost)...\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_lock(&g_chain_m2, RTOS_WAIT_FOREVER);

    kprintf("[A prio=%u] t=%u GOT M2 before Spoiler S!\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_unlock(&g_chain_m2);

    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

static void chain_spoiler_s(void *arg)
{
    (void)arg;
    sem_take(&g_start_chain_s, RTOS_WAIT_FOREVER);
    task_delay(25); /* wake after A blocks — C must already be prio 1 (< 2) */

    kprintf("[S prio=%u] t=%u Spoiler S running (after C & A finished!)\r\n",
            g_current_task->priority, systick_get_ticks());
    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

/* ================================================================== */
/*  Phase 5: Bounded Producer / Consumer Queue Stress Test             */
/* ================================================================== */

static sem_t g_start_queue;
static sem_t g_queue_done;

static void task_producer(void *arg)
{
    (void)arg;
    sem_take(&g_start_queue, RTOS_WAIT_FOREVER);

    for (uint32_t i = 0; i < Q_MSGS; i++) {
        test_msg_t msg = { .seq = i, .checksum = i ^ 0xA5A5A5A5u };
        rtos_err_t err = queue_send(&g_msg_queue, &msg, RTOS_WAIT_FOREVER);
        ASSERT(err == RTOS_OK);
        if ((i % 25u) == 0u) {
            task_delay(2); /* vary timing so queue empties & refills */
        }
    }
    kprintf("[PROD] Sent all %u messages\r\n", Q_MSGS);
    sem_give(&g_queue_done);
    for (;;) {
        task_delay(10000);
    }
}

static void task_consumer(void *arg)
{
    (void)arg;
    uint32_t lost = 0, dup = 0, bad_csum = 0;
    static uint8_t seen[Q_MSGS];

    sem_take(&g_start_queue, RTOS_WAIT_FOREVER);

    for (uint32_t k = 0; k < Q_MSGS; k++) {
        test_msg_t msg;
        rtos_err_t err = queue_recv(&g_msg_queue, &msg, RTOS_WAIT_FOREVER);
        ASSERT(err == RTOS_OK);

        if (msg.seq >= Q_MSGS || msg.checksum != (msg.seq ^ 0xA5A5A5A5u)) {
            bad_csum++;
        } else if (seen[msg.seq] != 0u) {
            dup++;
        } else {
            seen[msg.seq] = 1u;
        }
        if ((k % 15u) == 0u) {
            task_delay(3); /* slower consumer forces queue-full blocking */
        }
    }

    for (uint32_t i = 0; i < Q_MSGS; i++) {
        if (seen[i] == 0u) {
            lost++;
        }
    }

    kprintf("[QUEUE TEST] received=%u lost=%u dup=%u bad_csum=%u -> %s\r\n",
            Q_MSGS, lost, dup, bad_csum,
            (lost == 0u && dup == 0u && bad_csum == 0u) ? "PASS" : "FAIL");
    sem_give(&g_queue_done);
    for (;;) {
        task_delay(10000);
    }
}

/* ================================================================== */
/*  Coordinator Task (runs all phases cleanly in sequence)             */
/* ================================================================== */

static void run_pi_phase(const char *label, uint8_t enable_pi)
{
    kprintf("\r\n--- %s (inherit_prio=%u) ---\r\n", label, enable_pi);
    mutex_init_ex(&g_demo_mutex, enable_pi);

    sem_give(&g_start_l);
    sem_give(&g_start_m);
    sem_give(&g_start_h);

    for (int i = 0; i < 3; i++) {
        sem_take(&g_done_all, RTOS_WAIT_FOREVER);
    }
}

static void run_transitive_pi_phase(void)
{
    kprintf("\r\n--- PHASE 3: Transitive Priority Inheritance (A -> B -> C) ---\r\n");
    mutex_init(&g_chain_m1);
    mutex_init(&g_chain_m2);

    sem_give(&g_start_chain_c);
    sem_give(&g_start_chain_b);
    sem_give(&g_start_chain_s);
    sem_give(&g_start_chain_a);

    for (int i = 0; i < 4; i++) {
        sem_take(&g_chain_done, RTOS_WAIT_FOREVER);
    }
}

static void task_coordinator(void *arg)
{
    (void)arg;

    /* 1. Without Priority Inheritance */
    run_pi_phase("PHASE 1: WITHOUT Priority Inheritance", 0);
    uint32_t wait_no_pi = g_h_wait_ms;

    /* 2. With Priority Inheritance */
    run_pi_phase("PHASE 2: WITH Priority Inheritance", 1);
    uint32_t wait_with_pi = g_h_wait_ms;

    kprintf("\r\n[SUMMARY] H wait without PI = %u ms | H wait with PI = %u ms\r\n",
            wait_no_pi, wait_with_pi);

    /* 3. Transitive Priority Inheritance (A -> B -> C chain) */
    run_transitive_pi_phase();

    /* 4. Timeout & Negative Return Code Smoke Checks */
    kprintf("\r\n--- PHASE 4: Timeout & Negative Checks ---\r\n");
    sem_t tmp_sem;
    sem_init(&tmp_sem, 0, 1);
    uint32_t t0 = systick_get_ticks();
    rtos_err_t e1 = sem_take(&tmp_sem, 25);
    uint32_t t1 = systick_get_ticks();
    rtos_err_t e2 = mutex_unlock(&g_demo_mutex); /* not owner! */
    kprintf("[NEG] sem_take timeout=%d elapsed=%u ms | non-owner unlock=%d\r\n",
            (int)e1, (t1 - t0), (int)e2);
    ASSERT(e1 == RTOS_ERR_TIMEOUT);
    ASSERT(e2 == RTOS_ERR_NOT_OWNER);

    /* 5. Bounded Queue Stress Test */
    kprintf("\r\n--- PHASE 5: Bounded Queue Stress Test (%u msgs) ---\r\n", Q_MSGS);
    sem_give(&g_start_queue);
    sem_give(&g_start_queue);
    sem_take(&g_queue_done, RTOS_WAIT_FOREVER);
    sem_take(&g_queue_done, RTOS_WAIT_FOREVER);

    kprintf("\r\n=== MILESTONE 4 ALL DEMOS COMPLETE ===\r\n");
    for (;;) {
        task_delay(1000);
    }
}

int main(void)
{
    uart0_init();
    systick_init();
    sched_init();

    kprintf("\r\n========================================\r\n");
    kprintf("  RTOS Kernel -- Milestone 4: Sync & PI\r\n");
    kprintf("========================================\r\n\r\n");

    sem_init(&g_start_l, 0, 1);
    sem_init(&g_start_m, 0, 1);
    sem_init(&g_start_h, 0, 1);
    sem_init(&g_done_all, 0, 3);
    sem_init(&g_start_chain_c, 0, 1);
    sem_init(&g_start_chain_b, 0, 1);
    sem_init(&g_start_chain_s, 0, 1);
    sem_init(&g_start_chain_a, 0, 1);
    sem_init(&g_chain_done, 0, 4);
    sem_init(&g_start_queue, 0, 2);
    sem_init(&g_queue_done, 0, 2);
    queue_init(&g_msg_queue, g_q_storage, sizeof(test_msg_t), Q_CAP);

    task_create(&tcb_coord,   task_coordinator, NULL, stack_coord,   sizeof(stack_coord),   0, 5, "Coord");
    task_create(&tcb_h,       pi_worker_h,      NULL, stack_h,       sizeof(stack_h),       1, 5, "High");
    task_create(&tcb_m,       pi_worker_m,      NULL, stack_m,       sizeof(stack_m),       3, 5, "Med");
    task_create(&tcb_l,       pi_worker_l,      NULL, stack_l,       sizeof(stack_l),       5, 5, "Low");
    task_create(&tcb_chain_a, chain_worker_a,   NULL, stack_chain_a, sizeof(stack_chain_a), 1, 5, "ChainA");
    task_create(&tcb_chain_s, chain_spoiler_s,  NULL, stack_chain_s, sizeof(stack_chain_s), 2, 5, "SpoilerS");
    task_create(&tcb_chain_b, chain_worker_b,   NULL, stack_chain_b, sizeof(stack_chain_b), 3, 5, "ChainB");
    task_create(&tcb_chain_c, chain_worker_c,   NULL, stack_chain_c, sizeof(stack_chain_c), 5, 5, "ChainC");
    task_create(&tcb_prod,    task_producer,    NULL, stack_prod,    sizeof(stack_prod),    2, 5, "Prod");
    task_create(&tcb_cons,    task_consumer,    NULL, stack_cons,    sizeof(stack_cons),    2, 5, "Cons");

    sched_add_task(&tcb_coord);
    sched_add_task(&tcb_h);
    sched_add_task(&tcb_m);
    sched_add_task(&tcb_l);
    sched_add_task(&tcb_chain_a);
    sched_add_task(&tcb_chain_s);
    sched_add_task(&tcb_chain_b);
    sched_add_task(&tcb_chain_c);
    sched_add_task(&tcb_prod);
    sched_add_task(&tcb_cons);

    port_start_scheduler(&tcb_coord);
    return 0;
}
```

---

## Step 10 — Build and Run in QEMU

```powershell
cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="cmake/arm-none-eabi.cmake" `
      -DCMAKE_MAKE_PROGRAM="C:/ProgramData/chocolatey/bin/ninja.exe"
cmake --build build
qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic
```

### What You Should Observe

```text
--- PHASE 1: WITHOUT Priority Inheritance (inherit_prio=0) ---
[L prio=5] t=0 locking mutex
[L prio=5] t=0 acquired mutex, working 50 ms...
[H prio=1] t=10 requesting mutex...
[M prio=3] t=15 starting 400 ms CPU-bound work!
[M prio=3] t=415 finished CPU-bound work
[L prio=5] t=415 unlocking mutex
[H prio=1] t=415 GOT mutex! (waited 405 ms)       ← H starved behind M!

--- PHASE 2: WITH Priority Inheritance (inherit_prio=1) ---
[L prio=5] t=416 locking mutex
[L prio=5] t=416 acquired mutex, working 50 ms...
[H prio=1] t=426 requesting mutex...
[L prio=1] t=466 unlocking mutex                   ← L was boosted to prio=1!
[L prio=5] t=466 unlocked (restored prio=5)        ← L dropped back to prio=5
[H prio=1] t=466 GOT mutex! (waited 40 ms)         ← H finished promptly!
[M prio=3] t=466 starting 400 ms CPU-bound work!   ← M ran AFTER H!
[M prio=3] t=866 finished CPU-bound work

[SUMMARY] H wait without PI = 405 ms | H wait with PI = 40 ms

--- PHASE 3: Transitive Priority Inheritance (A -> B -> C) ---
[C prio=5] t=867 locking M1
[B prio=3] t=877 locking M2, then requesting M1...
[A prio=1] t=887 requesting M2 (triggers A->B->C boost)...
[C prio=1] t=927 unlocking M1 (should be boosted to prio=1!)   ← boosted 5 -> 1!
[C prio=5] t=927 unlocked M1 (restored prio=5)
[B prio=1] t=927 GOT M1, unlocking M1 & M2
[A prio=1] t=927 GOT M2 before Spoiler S!                       ← A ran before S!
[S prio=2] t=927 Spoiler S running (after C & A finished!)

--- PHASE 4: Timeout & Negative Checks ---
[NEG] sem_take timeout=-1 elapsed=25 ms | non-owner unlock=-4

--- PHASE 5: Bounded Queue Stress Test (200 msgs) ---
[PROD] Sent all 200 messages
[QUEUE TEST] received=200 lost=0 dup=0 bad_csum=0 -> PASS

=== MILESTONE 4 ALL DEMOS COMPLETE ===
```

*(Tick numbers may differ by ±1–2 ms depending on QEMU timer jitter.)*

---

## Step 11 — Host Unit Tests (`tests/host/`)

Following `context.md` Section 5 & 8, keep `kernel/` host-testable so you can unit-test **transitive inheritance chains**, **error return codes**, and **queue wraparound** with native GCC/Clang on your PC.

### 11.1 — Create Host Stubs (`tests/host/test_stubs.h` / `test_stubs.c`)

Provide minimal stubs for `port.h`, `systick.h`, `kprintf.h`, `assert.h`:
- `port_enter_critical()` / `port_exit_critical()`: no-op counters (you can even assert enter/exit balance!)
- `port_yield()`: increment `g_yield_count` so tests can verify preemption was requested
- `port_in_isr()`: return `g_fake_in_isr` so tests can exercise `RTOS_ERR_ISR`
- `systick_get_ticks()`: return `g_fake_tick` so timeout tests are deterministic

### 11.2 — Test Matrix to Implement

| Test Case | What It Proves |
|-----------|----------------|
| `test_sem_priority_wakeup` | Tasks at prio 5, 3, 1 wait on semaphore; `sem_give` wakes prio 1 first |
| `test_sem_timeout` | Timed wait expires in `sched_tick()`, removes `wait_node`, returns `RTOS_ERR_TIMEOUT` |
| `test_mutex_ownership_and_deadlock` | Non-owner unlock → `RTOS_ERR_NOT_OWNER`; re-lock → `RTOS_ERR_DEADLOCK` |
| `test_mutex_transitive_chain_abc` | C holds M1, B holds M2 & waits on M1, A waits on M2 → both B & C boosted to A's prio; restored on unlock |
| `test_mutex_multi_hold_restore` | Task holds M1 (prio 1 waiter) & M2 (prio 2 waiter); unlocking M1 drops priority to 2, not 5 |
| `test_mutex_waiter_timeout_unboosts` | High-prio waiter times out → owner's boosted priority recalculates down |
| `test_queue_wraparound_and_isr` | Fill/drain past `capacity` boundary; `queue_send_from_isr` returns `RTOS_ERR_FULL`; `queue_recv_from_isr` returns `RTOS_ERR_EMPTY` |
| `test_isr_guards` | Calling `sem_take`, `sem_give`, `mutex_lock`, `mutex_unlock`, `queue_send`, `queue_recv` with `g_fake_in_isr = 1` returns `RTOS_ERR_ISR` |

---

## Troubleshooting

| Symptom | Likely Cause | Fix |
|---------|-------------|-----|
| Task never resumes after `sem_give` / `mutex_unlock` | Forgot `port_yield()` or forgot `list_remove(&tcb->ready_node)` before re-adding to `ready_lists` | Inspect `sched_unblock_task()` and `sched_pick_next()` |
| HardFault when task times out on semaphore/mutex/queue | `wait_node` not removed from `wait_list` in `sched_tick()`, or `wait_node` not initialized in `task_create()` | Verify `list_init(&tcb->wait_node)` and `sched_tick()` `TASK_BLOCKED` branch |
| `L` stays boosted to prio 1 forever after unlocking | `held_mutexes` not initialized in `task_create()`, or `mutex_recalc_chain()` not called on unlock | Check `list_init(&tcb->held_mutexes)` and `list_remove(&m->held_node)` |
| `H` still starves in Phase 2 (`inherit_prio = 1`) | `sched_set_priority()` forgot to set `ready_bitmap` bit for boosted priority, or `port_yield()` missing when `L` is boosted | Check `ready_bitmap |= (1u << new_prio)` in `sched_set_priority()` |
| Linker error `undefined reference to memcpy` | Used `memcpy` directly under `-nostdlib -fno-builtin` | Use `copy_bytes()` in `queue.c` |
| Garbled UART output during stress test | Two equal-priority tasks preempting mid-`kprintf()` | Expected if unguarded; keep `kprintf` outside tight loops or serialize demo prints |

---

## Critical Section Audit

| Function | Why Protected |
|----------|--------------|
| `sched_block_current()` | Atomically removes running task from `ready_lists[]` and inserts into `wait_list` + `delay_list` |
| `sched_unblock_task()` | Removes woken task from `delay_list` + `wait_list` and adds to `ready_lists[]`; can race with `SysTick_Handler` |
| `sched_set_priority()` | Updates `ready_lists[]`, `ready_bitmap`, or `wait_list` ordering atomically |
| `sem_take()` / `sem_give_internal()` | Prevents lost wakeup between checking `sem->count == 0` and blocking on `wait_list` |
| `mutex_lock()` / `mutex_unlock()` | Protects `m->owner`, `held_mutexes`, and transitive priority propagation across tasks |
| `queue_send()` / `queue_recv()` / `_from_isr()` | Protects `head`, `tail`, `count`, ring buffer copy, and direct waiter handoff |

---

## Acceptance Checklist

- [ ] **Clean build:** `cmake --build build` succeeds with zero warnings under `-Wall -Wextra -Werror`
- [ ] **Counting semaphore:** priority-ordered wakeups and timed waits work (`RTOS_ERR_TIMEOUT` on expiry)
- [ ] **Mutex:** ownership enforced (`RTOS_ERR_NOT_OWNER`), transitive priority inheritance (`A → B → C`) implemented, multi-mutex unlock restores properly
- [ ] **Priority-inversion demo:** QEMU log with timestamps shows `H` starving without PI and finishing promptly with PI
- [ ] **Message queue:** bounded producer/consumer stress test delivers all `200` messages with `lost=0`, `dup=0`, `bad_csum=0`
- [ ] **ISR rule:** blocking calls from ISR return `RTOS_ERR_ISR`; `_from_isr` variants never block
- [ ] **Host unit tests:** all primitives, error paths, and inheritance chains pass on host

---

## Key Concepts to Understand (Interview Prep)

1. **Why Priority Inheritance ≠ Priority Ceiling Protocol (PCP):**
   Priority inheritance reacts *after* a high-priority task blocks on a mutex, boosting the owner dynamically. It does **not** prevent deadlocks (if `A` locks `M1` then `M2`, and `B` locks `M2` then `M1`) and can incur chained blocking. Priority Ceiling assigns each mutex a static ceiling equal to the highest-priority task that can ever lock it (used in hard real-time / avionics like OSEK/ARINC), preventing both deadlocks and chained blocking at the cost of requiring all mutex users to be declared statically upfront.
2. **Why `sem_give()` transfers the token directly instead of incrementing `count`:**
   Prevents a stolen wakeup where a third task calls `sem_take(..., 0)` between `sem_give()` and the woken task running.
3. **Why `tcb_t` needs separate `ready_node` and `wait_node`:**
   A task doing a timed wait sits on *both* `delay_list` and the primitive's `wait_list` simultaneously until whichever wakes it first removes it from both.
4. **Why mutexes cannot be unlocked from an ISR:**
   ISRs do not run as tasks (`g_current_task` belongs to whichever random task was preempted), so an ISR has no TCB to own a mutex or inherit priority.

---

## What Comes Next (Milestone 5 Preview)

Milestone 5 turns your RTOS into a **self-diagnosing** kernel:
- Stack canary checking on every context switch + stack high-water-mark API
- Assembly `HardFault_Handler` that inspects bit 2 of `EXC_RETURN` (`LR`) to extract MSP vs PSP stacked registers (`R0–R3, R12, LR, PC, xPSR`)
- Human-readable decoding of `CFSR`, `HFSR`, `MMFAR`, `BFAR` and trapping divide-by-zero / unaligned access via `SCB->CCR`
