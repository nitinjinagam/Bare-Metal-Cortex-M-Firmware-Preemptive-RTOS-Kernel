#include "sched.h"
#include "list.h"
#include "port.h"
#include "systick.h"
#include "task.h"
#include "rtos_err.h"
#include <stdbool.h>
#include <stddef.h>

// static tcb_t *s_tasks[MAX_TASKS];
// static uint8_t s_task_count = 0;
// static uint8_t s_current_idx = 0;

/*  Priority Bitmap and Ready Lists  */
static uint8_t ready_bitmap = 0;
static list_node_t ready_lists[NUM_PRIORITIES];

/*  Delay List  */
static list_node_t delay_list;

/*  Idle Task */
#define IDLE_STACK_SIZE 256 /* bytes — idle task does almost nothing */
static uint32_t idle_stack[IDLE_STACK_SIZE / sizeof(uint32_t)];
static tcb_t idle_task;

static void idle_task_fn(void *arg) {
    (void)arg;
    for (;;) {
        /* Wait For Interrupt to save power when idle. */
        port_wfi();
    }
}

static inline uint8_t find_highest_priority(void) {
    /* __builtin_ctz returns the number of trailing zero bits,
     * i.e. the index of the LEAST-significant set bit.
     * That corresponds to the numerically lowest priority number,
     * which is the HIGHEST scheduling priority.
     * Safe: the idle task guarantees ready_bitmap is never 0. */
    return (uint8_t)__builtin_ctz(ready_bitmap);
}

void sched_init(void) {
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
    task_create(&idle_task, idle_task_fn, NULL, idle_stack, sizeof(idle_stack),
                NUM_PRIORITIES - 1, /* priority 7 = lowest */
                DEFAULT_TIME_SLICE, "Idle");

    sched_add_task(&idle_task);
}

void sched_add_task(tcb_t *task) {
    /*
     * CRITICAL SECTION: protects ready_lists[] and ready_bitmap.
     *
     * Why needed: sched_add_task() can be called from thread context
     * while SysTick_Handler (which calls sched_tick → sched_wake_task
     * → sched_add_task) can fire at any time.
     */
    uint32_t key = port_enter_critical();

    task->state = TASK_READY;
    task->time_slice = task->time_slice_reload;

    /* Append to the tail of the appropriate priority's ready list */
    list_append(&ready_lists[task->priority], &task->ready_node);

    /* Set the bitmap bit for this priority */
    ready_bitmap |= (1u << task->priority);

    port_exit_critical(key);
}

void sched_remove_task(tcb_t *task) {
    /*
     * CRITICAL SECTION: protects ready_lists[] and ready_bitmap.
     *
     * Why needed: same as sched_add_task — concurrent access from
     * thread and ISR contexts.
     */
    uint32_t key = port_enter_critical();

    list_remove(&task->ready_node);

    /* If this priority's list is now empty, clear its bitmap bit */
    if (list_is_empty(&ready_lists[task->priority])) {
        ready_bitmap &= ~(1u << task->priority);
    }

    port_exit_critical(key);
}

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

    // Doubt: How do we know we are removing the node from delay list here??
    // Ans: No, we are not  removing it from ready list here. We only call unblock on the nodes 
    // which are in waitlist and delay list as the task exists in both lists simultaneously.
    // Doubt: What does "no-op if self-linked from RTOS_WAIT_FOREVER" mean??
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
            // Append at head if state is TASK_RUNNING to continue the execution after priority update
            list_prepend(&ready_lists[new_prio], &task->ready_node); 
        } else {
            list_append(&ready_lists[new_prio], &task->ready_node);
        }
        ready_bitmap |= (1u << new_prio);
    } else {
        /* TASK_DELAYED or TASK_BLOCKED: ready_node is not in ready_lists */
        task->priority = new_prio;

        /* If blocked on a priority-ordered wait_list, reposition it by removing and adding again */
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

/*  sched_pick_next — called by PendSV */
tcb_t *sched_pick_next(void) {

    /* 0. Verify the outgoing task did not overflow its stack before switching away */
    if (g_current_task != NULL) {
        task_check_stack_canary(g_current_task);
    }
    
    /* 1. Mark the outgoing task as READY (unless it was delayed/blocked,
     *    in which case sched_delay_task already changed its state). */
    if (g_current_task != NULL && g_current_task->state == TASK_RUNNING) {
        g_current_task->state = TASK_READY;
    }

    /* 2. Find the highest-priority non-empty list */
    uint8_t prio = find_highest_priority();

    /* 3. Get the head of that list — this is the next task to run */
    list_node_t *node = list_head(&ready_lists[prio]);
    tcb_t *next_task = CONTAINER_OF(node, tcb_t, ready_node);

    /* 4. Round-robin: move this task to the TAIL of its priority list.
     *    Next time we pick from this priority, the next task in line runs. */
    list_remove(node);
    list_append(&ready_lists[prio], node);

    /* 5. Mark the incoming task as RUNNING. */
    next_task->state = TASK_RUNNING;

    return next_task;
}

/*  sched_tick — called from SysTick_Handler every 1 ms */
static inline int tick_reached(uint32_t current, uint32_t target) { 
    return (int32_t)(current - target) >= 0; 
}

void sched_tick(void) {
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
    bool need_preempt = false;
    list_node_t *node = delay_list.next;
    while (node != &delay_list) {

        list_node_t *next_node = node->next; /* save next before removal */
        tcb_t *task = CONTAINER_OF(node, tcb_t, ready_node);

        if (tick_reached(now, task->wake_tick)) {
            /* Remove from delay list */
            list_remove(node);

            if (task->state == TASK_BLOCKED) {
                /* Timed out while blocked on a semaphore, mutex, or queue */
                list_remove(&task->wait_node);
                task->wait_list   = NULL;
                task->wait_data   = NULL;
                task->wait_status = RTOS_ERR_TIMEOUT;

                // Doubt: What is happening here?? 
                if (task->wait_timeout_cb != NULL) {
                    task->wait_timeout_cb(task);
                    task->wait_timeout_cb = NULL;
                }
            }

            /* Put back on its ready list */
            task->state = TASK_READY;
            task->time_slice = task->time_slice_reload;
            if (g_current_task != NULL && task->priority < g_current_task->priority)
                need_preempt = true;
            list_append(&ready_lists[task->priority], &task->ready_node);
            ready_bitmap |= (1u << task->priority);
        }

        node = next_node;
    }

    /* ---- 2. Time-slice accounting for the current task ---- */
    if (g_current_task != NULL && g_current_task->state == TASK_RUNNING) {
        if (need_preempt) {
            // Higher-priority task just woke — preempt immediately
            g_current_task->time_slice = g_current_task->time_slice_reload;
            port_yield();
        } else {
            g_current_task->time_slice--;
            if (g_current_task->time_slice == 0) {
                /* Time slice expired — reset and request a context switch.
                 * PendSV will call sched_pick_next(), which does
                 * round-robin rotation on this priority's list. */
                g_current_task->time_slice = g_current_task->time_slice_reload;
                port_yield();
            }
        }
    }

    port_exit_critical(key);
}

void sched_delay_task(tcb_t *task, uint32_t ticks) {
    /*
     * CRITICAL SECTION: modifies ready list, delay list, and bitmap.
     */
    uint32_t key = port_enter_critical();

    /* Remove from ready list */
    list_remove(&task->ready_node);
    if (list_is_empty(&ready_lists[task->priority])) {
        ready_bitmap &= ~(1u << task->priority);
    }

    /* Calculate wake-up tick (wraparound-safe: unsigned addition wraps) */
    task->wake_tick = systick_get_ticks() + ticks;
    task->state = TASK_DELAYED;

    /* Add to delay list (unsorted — sched_tick scans everything) */
    list_append(&delay_list, &task->ready_node);

    port_exit_critical(key);
}

void sched_wake_task(tcb_t *task) {
    /*
     * CRITICAL SECTION: modifies delay list, ready list, and bitmap.
     */
    uint32_t key = port_enter_critical();

    /* Remove from delay list */
    list_remove(&task->ready_node);

    /* Put back on ready list */
    task->state = TASK_READY;
    task->time_slice = task->time_slice_reload;
    list_append(&ready_lists[task->priority], &task->ready_node);
    ready_bitmap |= (1u << task->priority);

    port_exit_critical(key);
}

tcb_t *sched_get_idle_task(void) { return &idle_task; }