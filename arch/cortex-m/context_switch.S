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
    MRS     R0, PSP        /* R0 = current Program Stack Pointer (PSP) (points to auto-stacked frame) */
    STMDB   R0!, {R4-R11}   /* push R4-R11 below the hardware frame; R0 updated */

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
    LDMIA   R0!, {R4-R11}   /* pop R4-R11; R0 advances past them           */
    MSR     PSP, R0          /* set Program Stack Pointer (PSP) to point at the auto-stacked frame  */

    /* ── 7. Re-enable interrupts and return ────────────────────────────── */
    CPSIE   I
    BX      LR               /* EXC_RETURN 0xFFFFFFFD → Thread mode, Program Stack Pointer (PSP)   */

    .size PendSV_Handler, . - PendSV_Handler