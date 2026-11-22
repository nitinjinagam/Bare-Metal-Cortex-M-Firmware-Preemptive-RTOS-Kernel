#ifndef SCHED_H
#define SCHED_H

#include "task.h"
#include <stdint.h>

#define MAX_TASKS 8

void   sched_init(void);
void   sched_add_task(tcb_t *tcb);
tcb_t *sched_pick_next(void);   /* called by PendSV — returns next TCB */

#endif /* SCHED_H */