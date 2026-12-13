#ifndef FAULT_H
#define FAULT_H

#include <stdint.h>

/* Hardware-stacked exception frame layout (ARMv7-M, low -> high address) */
typedef struct {
    uint32_t r0;
    uint32_t r1;
    uint32_t r2;
    uint32_t r3;
    uint32_t r12;
    uint32_t lr;
    uint32_t pc;
    uint32_t xpsr;
} fault_stack_frame_t;

/*
 * Enable separate MemManage, BusFault, and UsageFault handlers in SCB->SHCSR,
 * and enable divide-by-zero + unaligned access traps in SCB->CCR.
 */
void fault_init(void);

/*
 * Enable minimal 2-region MPU guards with PRIVDEFENA=1:
 *   Region 0: 0x00000000 (32 B, No Access, XN) -> catches NULL dereferences
 *   Region 1: 0x20000000 (64 KB, RW, XN)       -> catches execute-from-SRAM-data
 */
void fault_enable_mpu_guards(void);

/* C fault decoder invoked from fault_asm.S (never returns). */
void fault_handler(const fault_stack_frame_t *frame, uint32_t exc_return, uint32_t fault_type)
    __attribute__((noreturn));

#endif /* FAULT_H */