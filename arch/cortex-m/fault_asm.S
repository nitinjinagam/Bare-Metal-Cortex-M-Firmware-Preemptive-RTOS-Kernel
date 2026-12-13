/* fault_asm.S — Cortex-M3 fault exception trampolines
 *
 * Determines whether the stacked exception frame [R0-R3, R12, LR, PC, xPSR]
 * was pushed onto MSP (EXC_RETURN bit 2 == 0) or PSP (EXC_RETURN bit 2 == 1),
 * and tail-calls fault_handler(frame, exc_return, fault_type).
 */

    .syntax unified
    .thumb
    .text

    .extern fault_handler

    .global HardFault_Handler
    .type   HardFault_Handler, %function
HardFault_Handler:
    MOVS    R2, #0              /* fault_type = 0 (HardFault) */
    B       fault_common
    .size   HardFault_Handler, . - HardFault_Handler

    .global MemManage_Handler
    .type   MemManage_Handler, %function
MemManage_Handler:
    MOVS    R2, #1              /* fault_type = 1 (MemManage) */
    B       fault_common
    .size   MemManage_Handler, . - MemManage_Handler

    .global BusFault_Handler
    .type   BusFault_Handler, %function
BusFault_Handler:
    MOVS    R2, #2              /* fault_type = 2 (BusFault) */
    B       fault_common
    .size   BusFault_Handler, . - BusFault_Handler

    .global UsageFault_Handler
    .type   UsageFault_Handler, %function
UsageFault_Handler:
    MOVS    R2, #3              /* fault_type = 3 (UsageFault) */
    B       fault_common
    .size   UsageFault_Handler, . - UsageFault_Handler

    .type   fault_common, %function
fault_common:
    TST     LR, #4              /* Bit 2 of EXC_RETURN: 0 = MSP, 1 = PSP */
    ITE     EQ
    MRSEQ   R0, MSP             /* arg0: stacked frame pointer (MSP)     */
    MRSNE   R0, PSP             /* arg0: stacked frame pointer (PSP)     */
    MOV     R1, LR              /* arg1: EXC_RETURN value                */
    B       fault_handler     /* tail-call C decoder (never returns)   */
    .size   fault_common, . - fault_common