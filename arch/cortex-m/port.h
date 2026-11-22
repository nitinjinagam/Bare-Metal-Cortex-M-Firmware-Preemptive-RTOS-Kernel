#ifndef PORT_H
#define PORT_H

#include <stdint.h>
#include "task.h"

/* Configure SysTick and PendSV priorities, then launch first task via SVC. */
void port_start_scheduler(tcb_t *first_task);

/* Trigger a PendSV (yield request). */
void port_yield(void);

#endif /* PORT_H */