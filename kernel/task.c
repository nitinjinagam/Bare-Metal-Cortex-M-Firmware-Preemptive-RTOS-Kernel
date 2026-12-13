#include "task.h"
#include "assert.h"
#include "kprintf.h"
#include "port.h"
#include "sched.h"
#include <string.h>

tcb_t *g_current_task = NULL;

/* Called if a task entry function returns — should never happen. */
static void task_exit_error(void) { ASSERT(0); }

void task_yield(void) {
    if (g_current_task) {
        g_current_task->state = TASK_READY;
    }
    port_yield(); /* sets PENDSVSET; PendSV fires after this returns */
}

void task_delay(uint32_t ticks) {
    /*
     * Move the current task to the delay list and trigger a
     * context switch. The task will be woken automatically by
     * sched_tick() after 'ticks' SysTick periods.
     */
    ASSERT(g_current_task != NULL);
    ASSERT(ticks > 0);

    sched_delay_task(g_current_task, ticks);
    port_yield(); /* trigger PendSV — scheduler picks the next ready task */
}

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

    /* Auto-stacked frame (high → low address) */
    *(--top) = 0x01000000u;                            /* xPSR: Thumb bit set            */
    *(--top) = (uint32_t)(uintptr_t)entry;             /* PC                             */
    *(--top) = (uint32_t)(uintptr_t)task_exit_error;   /* LR                             */
    *(--top) = 0x00000000u;                            /* R12                            */
    *(--top) = 0x00000000u;                            /* R3                             */
    *(--top) = 0x00000000u;                            /* R2                             */
    *(--top) = 0x00000000u;                            /* R1                             */
    *(--top) = (uint32_t)(uintptr_t)arg;               /* R0: task argument              */

    /* Software-saved frame: R11–R4 */
    *(--top) = 0x00000000u; /* R11 */
    *(--top) = 0x00000000u; /* R10 */
    *(--top) = 0x00000000u; /* R9  */
    *(--top) = 0x00000000u; /* R8  */
    *(--top) = 0x00000000u; /* R7  */
    *(--top) = 0x00000000u; /* R6  */
    *(--top) = 0x00000000u; /* R5  */
    *(--top) = 0x00000000u; /* R4  */

    tcb->sp = top;
    tcb->state = TASK_READY;
    tcb->priority = priority;
    tcb->base_priority = priority;
    tcb->time_slice = (time_slice > 0) ? time_slice : DEFAULT_TIME_SLICE;
    tcb->time_slice_reload = tcb->time_slice;
    tcb->delay = 0;
    tcb->wake_tick = 0;
    tcb->name = name;
    tcb->stack_base = stack;
    tcb->stack_size = stack_size;

    /* Initialise list nodes to safe self-linked state */
    list_init(&tcb->ready_node);
    list_init(&tcb->wait_node);
    list_init(&tcb->held_mutexes);

    tcb->wait_list       = NULL;
    tcb->waiting_mutex   = NULL;
    tcb->wait_data       = NULL;
    tcb->wait_status     = 0;
    tcb->wait_timeout_cb = NULL;

    kprintf("[TASK] Created '%s' (prio=%u, slice=%u, stack=0x%x)\r\n", name, priority, tcb->time_slice, (uint32_t)(uintptr_t)stack);
}

void task_check_stack_canary(const tcb_t *tcb) {
    if (tcb == NULL || tcb->stack_base == NULL) {
        return;
    }

	// Check if the stack canary is corrupted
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

	// Check if the SP is inside the canary zone or outisde the stack buffer entirely
	// Note: SP can cross the canary zone or outisde the stack buffer entirely
	// and still not change the canary number so this check is essential as well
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

	// Indicates 0 usable stack space from the very beginning
	// Entire usable stack space is consumed by canary zone itself
	if (total_words <= STACK_CANARY_WORDS) {
        return tcb->stack_size;
    }

	// Checking from the base where the data doesnt match the paint word
    uint32_t idx = STACK_CANARY_WORDS;
    while (idx < total_words && tcb->stack_base[idx] == STACK_PAINT_WORD) {
        idx++;
    }

    /* Words from stack_base[STACK_CANARY_WORDS] up to idx-1 were never touched */
    uint32_t peak_used_words = total_words - idx;

    return peak_used_words * (uint32_t)sizeof(uint32_t);
}