#include "task.h"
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
    port_yield();   /* sets PENDSVSET; PendSV fires after this returns */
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

    kprintf("[TASK] Created task '%s' (prio=%u, stack_base=0x%x, sp=0x%x)\r\n",
            tcb->name, tcb->priority, (uint32_t)tcb->stack_base, (uint32_t)tcb->sp);
}