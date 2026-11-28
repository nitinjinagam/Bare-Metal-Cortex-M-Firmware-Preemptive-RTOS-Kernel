#include "port.h"
#include "task.h"

/* System Control Block registers */
#define SHPR3 (*((volatile uint32_t *)0xE000ED20u))
#define ICSR (*((volatile uint32_t *)0xE000ED04u))
#define PENDSVSET (1u << 28)

/* CONTROL register bit */
#define CONTROL_SPSEL (1u << 1) /* 1 = Thread mode uses Program Stack Pointer (PSP) */

void port_yield(void) {
    /* Request a PendSV exception — the actual switch happens when
       all higher-priority exceptions (including SysTick) have finished. */
    ICSR = PENDSVSET;
    /* Memory barrier: ensure the write is visible before we return. */
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

/* ── SVC handler written in C ───────────────────────────────────────────── *
 * Called once by port_start_scheduler() via `SVC #0`.                      *
 * Sets Program Stack Pointer (PSP) = first_task->sp + 16 words (top of software-saved area),       *
 * switches CONTROL to Thread/Program Stack Pointer (PSP), then returns with EXC_RETURN 0xFFFFFFFD. *
 * The CPU then unstacks the auto-stacked frame and jumps to the task entry. */
__attribute__((naked)) void SVC_Handler(void) {
    __asm volatile("LDR     R0, =g_current_task    \n"
                   "LDR     R0, [R0]               \n" /* R0 = first tcb_t * */
                   "LDR     R0, [R0, #0]           \n" /* R0 = tcb->sp       */
                   /* Skip the software-saved R4–R11 (8 words = 32 bytes)
                      because we initialised them to zero — no need to load them. */
                   "ADD     R0, R0, #32            \n"
                   "MSR     PSP, R0                \n" /* Program Stack Pointer (PSP) = top of auto-stacked frame */
                   "MOV     R0, #2                 \n" /* CONTROL: SPSEL=1 (Program Stack Pointer (PSP)), nPRIV=0 */
                   "MSR     CONTROL, R0            \n"
                   "ISB                            \n"
                   "LDR     LR, =0xFFFFFFFD        \n"
                   "BX      LR                     \n" /* EXC_RETURN 0xFFFFFFFD */
                   ::
                       : "r0", "memory");
}

void port_start_scheduler(tcb_t *task) {
    /* Set PendSV to lowest priority (0xFF) and SysTick just above (0xE0).
       Both are in SHPR3: bits [31:24] = SysTick, bits [23:16] = PendSV. */
    SHPR3 = (0xE0u << 24) | (0xFFu << 16);

    /* Point g_current_task at the first task before the SVC fires. */
    g_current_task = task;
    task->state = TASK_RUNNING;

    /* Trigger SVC #0 — CPU enters SVC_Handler, which sets up Program Stack Pointer (PSP),
       switches CONTROL, and returns to Thread mode on Program Stack Pointer (PSP). */
    __asm volatile("SVC #0" ::: "memory");

    /* Execution never returns here. */
    for (;;) {
    }
}