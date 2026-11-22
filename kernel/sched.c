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