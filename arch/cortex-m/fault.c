#include "fault.h"
#include "kprintf.h"
#include "task.h"
#include <stddef.h>
#include <stdint.h>

/* ================================================================== */
/*  ARMv7-M System Control Block (SCB) & MPU Registers                */
/* ================================================================== */
#define SCB_CCR    (*((volatile uint32_t *)0xE000ED14u))
#define SCB_SHCSR  (*((volatile uint32_t *)0xE000ED24u))
#define SCB_CFSR   (*((volatile uint32_t *)0xE000ED28u))
#define SCB_HFSR   (*((volatile uint32_t *)0xE000ED2Cu))
#define SCB_MMFAR  (*((volatile uint32_t *)0xE000ED34u))
#define SCB_BFAR   (*((volatile uint32_t *)0xE000ED38u))

/* SCB->CCR bits */
#define CCR_UNALIGN_TRP (1u << 3)
#define CCR_DIV_0_TRP   (1u << 4)

/* SCB->SHCSR bits */
#define SHCSR_MEMFAULTENA (1u << 16)
#define SHCSR_BUSFAULTENA (1u << 17)
#define SHCSR_USGFAULTENA (1u << 18)

/* SCB->CFSR bit masks: MMFSR [7:0], BFSR [15:8], UFSR [31:16] */
#define CFSR_IACCVIOL    (1u << 0)
#define CFSR_DACCVIOL    (1u << 1)
#define CFSR_MUNSTKERR   (1u << 3)
#define CFSR_MSTKERR     (1u << 4)
#define CFSR_MMARVALID   (1u << 7)

#define CFSR_IBUSERR     (1u << 8)
#define CFSR_PRECISERR   (1u << 9)
#define CFSR_IMPRECISERR (1u << 10)
#define CFSR_UNSTKERR    (1u << 11)
#define CFSR_STKERR      (1u << 12)
#define CFSR_BFARVALID   (1u << 15)

#define CFSR_UNDEFINSTR  (1u << 16)
#define CFSR_INVSTATE    (1u << 17)
#define CFSR_INVPC       (1u << 18)
#define CFSR_NOCP        (1u << 19)
#define CFSR_UNALIGNED   (1u << 24)
#define CFSR_DIVBYZERO   (1u << 25)

/* SCB->HFSR bits */
#define HFSR_VECTTBL     (1u << 1)
#define HFSR_FORCED      (1u << 30)
#define HFSR_DEBUGEVT    (1u << 31)

/* MPU registers (PMSAv7) */
#define MPU_TYPE (*((volatile uint32_t *)0xE000ED90u))
#define MPU_CTRL (*((volatile uint32_t *)0xE000ED94u))
#define MPU_RNR  (*((volatile uint32_t *)0xE000ED98u))
#define MPU_RBAR (*((volatile uint32_t *)0xE000ED9Cu))
#define MPU_RASR (*((volatile uint32_t *)0xE000EDA0u))

#define MPU_CTRL_ENABLE     (1u << 0)
#define MPU_CTRL_PRIVDEFENA (1u << 2)

#define MPU_RASR_ENABLE     (1u << 0)
#define MPU_RASR_SIZE(n)    (((uint32_t)(n) & 0x1Fu) << 1) /* size = 2^(n+1) bytes */
#define MPU_RASR_C          (1u << 17)
#define MPU_RASR_AP_NO      (0u << 24)
#define MPU_RASR_AP_RW      (3u << 24)
#define MPU_RASR_XN         (1u << 28)

void fault_init(void) {
    /* Enable MemManage, BusFault, and UsageFault separately */
    SCB_SHCSR |= SHCSR_MEMFAULTENA | SHCSR_BUSFAULTENA | SHCSR_USGFAULTENA;

    /* Trap unaligned word/halfword accesses and integer divide-by-zero */
    SCB_CCR |= CCR_UNALIGN_TRP | CCR_DIV_0_TRP;

    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

void fault_enable_mpu_guards(void) {
    if (MPU_TYPE == 0u) {
        return;
    }

    MPU_CTRL = 0u; /* Disable while configuring */

    /* Region 0: Null page guard 0x00000000..0x0000001F (32 bytes, No Access, XN) */
    // RNR:Region Number Register
    MPU_RNR  = 0u;  // selecting MPU Region 0 as the active region to configure
    // RBAR: Region Base Address Register
    MPU_RBAR = 0x00000000u; // Setting the starting physical memory address of selected active region as 0
    // RASR: Region Attribute and Size Register -> 32 bit register
    // MPU_RASR_XN: Excecute Never -> Bit 28
    // MPU_RASR_AP_NO: Access Permission - No access -> Bits 24-26
    // MPU_RASR_SIZE: Region size -> Bits 1-5 Formula for region size is 2^(n+1), here n is 4 so 2^5 = 32bytes (0x00000000..0x0000001F)
    // MPU_RASR_ENABLE: Activates region -> Bit 0
    MPU_RASR = MPU_RASR_XN | MPU_RASR_AP_NO | MPU_RASR_SIZE(4u) | MPU_RASR_ENABLE; // 

    /* Region 1: SRAM 0x20000000..0x2000FFFF (64 KB, Full RW, Execute-Never) */
    MPU_RNR  = 1u;
    MPU_RBAR = 0x20000000u;
    // MPU_RASR_AP_RW: Access Permission - Read Write -> Bits 24-26
    // MPU_RASR_C: Cachable - Setting the selected memory region as normal memory (check the doubts .txt for more info) ->  Bit 17
    MPU_RASR = MPU_RASR_XN | MPU_RASR_AP_RW | MPU_RASR_C | MPU_RASR_SIZE(15u) | MPU_RASR_ENABLE;

    /* Enable MPU + default background map for privileged accesses outside regions */
    // MPU_CTRL: Control Register -> master control register for memory protection unit
    // MPU_CTRL_ENABLE: Truns the MPU on -> Bit 0
    // MPU_CTRL_PRIVDEFENA: Privileged Default Memory Map Enable -> Bit 2 (check the doubts .txt for more info)
    MPU_CTRL = MPU_CTRL_ENABLE | MPU_CTRL_PRIVDEFENA;
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
}

static const char *fault_type_name(uint32_t fault_type) {
    switch (fault_type) {
        case 0u: return "HardFault";
        case 1u: return "MemManage";
        case 2u: return "BusFault";
        case 3u: return "UsageFault";
        default: return "UnknownFault";
    }
}

static void decode_cfsr(uint32_t cfsr) {
    kprintf_polled("  CFSR Flags:\r\n");
    if (cfsr == 0u) {
        kprintf_polled("    (none)\r\n");
        return;
    }

    /* MMFSR [7:0] */
    if (cfsr & CFSR_IACCVIOL)    kprintf_polled("    [MMFSR] IACCVIOL   : Instruction access violation (XN / MPU)\r\n");
    if (cfsr & CFSR_DACCVIOL)    kprintf_polled("    [MMFSR] DACCVIOL   : Data access violation\r\n");
    if (cfsr & CFSR_MUNSTKERR)   kprintf_polled("    [MMFSR] MUNSTKERR  : MemManage fault on exception unstacking\r\n");
    if (cfsr & CFSR_MSTKERR)     kprintf_polled("    [MMFSR] MSTKERR    : MemManage fault on exception stacking\r\n");
    if (cfsr & CFSR_MMARVALID)   kprintf_polled("    [MMFSR] MMARVALID  : MMFAR holds valid fault address\r\n");

    /* BFSR [15:8] */
    if (cfsr & CFSR_IBUSERR)     kprintf_polled("    [BFSR]  IBUSERR    : Instruction bus error\r\n");
    if (cfsr & CFSR_PRECISERR)   kprintf_polled("    [BFSR]  PRECISERR  : Precise data bus error\r\n");
    if (cfsr & CFSR_IMPRECISERR) kprintf_polled("    [BFSR]  IMPRECISERR: Imprecise data bus error\r\n");
    if (cfsr & CFSR_UNSTKERR)    kprintf_polled("    [BFSR]  UNSTKERR   : BusFault on exception unstacking\r\n");
    if (cfsr & CFSR_STKERR)      kprintf_polled("    [BFSR]  STKERR     : BusFault on exception stacking\r\n");
    if (cfsr & CFSR_BFARVALID)   kprintf_polled("    [BFSR]  BFARVALID  : BFAR holds valid fault address\r\n");

    /* UFSR [31:16] */
    if (cfsr & CFSR_UNDEFINSTR)  kprintf_polled("    [UFSR]  UNDEFINSTR : Undefined instruction\r\n");
    if (cfsr & CFSR_INVSTATE)    kprintf_polled("    [UFSR]  INVSTATE   : Invalid EPSR state (e.g. Thumb bit = 0)\r\n");
    if (cfsr & CFSR_INVPC)       kprintf_polled("    [UFSR]  INVPC      : Invalid EXC_RETURN load to PC\r\n");
    if (cfsr & CFSR_NOCP)        kprintf_polled("    [UFSR]  NOCP       : Coprocessor access attempted\r\n");
    if (cfsr & CFSR_UNALIGNED)   kprintf_polled("    [UFSR]  UNALIGNED  : Unaligned memory access\r\n");
    if (cfsr & CFSR_DIVBYZERO)   kprintf_polled("    [UFSR]  DIVBYZERO  : Integer divide by zero\r\n");
}

static void decode_hfsr(uint32_t hfsr) {
    kprintf_polled("  HFSR Flags:\r\n");
    if (hfsr == 0u) {
        kprintf_polled("    (none)\r\n");
        return;
    }
    if (hfsr & HFSR_VECTTBL)  kprintf_polled("    [HFSR] VECTTBL  : BusFault on vector table read\r\n");
    if (hfsr & HFSR_FORCED)   kprintf_polled("    [HFSR] FORCED   : Escalated configurable fault\r\n");
    if (hfsr & HFSR_DEBUGEVT) kprintf_polled("    [HFSR] DEBUGEVT : Debug event occurred\r\n");
}

__attribute__((noreturn)) void fault_handler(const fault_stack_frame_t *frame, uint32_t exc_return, uint32_t fault_type) {
    
    // SCB: System Control Block
    // hfsr: HardFault Status Register
    // mmfsr: MemManagerFault Status Register
    // bfsr: BusFault Status Register
    // cfsr: ConfigurableFault Status Register -> contains MemManagerFault, BusFault, UsageFault info.
    uint32_t cfsr  = SCB_CFSR;
    uint32_t hfsr  = SCB_HFSR;
    uint32_t mmfar = SCB_MMFAR;
    uint32_t bfar  = SCB_BFAR;

    // Check the bit 2 of LR to know if its from PSP (Program Stack Pointer) or MSP (Main Stack Pointer)
    int from_psp   = (exc_return & 0x4u) != 0u;

    kprintf_polled("\r\n==================================================\r\n");
    kprintf_polled("  CPU FAULT: %s\r\n", fault_type_name(fault_type));
    kprintf_polled("==================================================\r\n");

    if (from_psp && g_current_task != NULL) {
        kprintf_polled("  Task       : %s (prio=%u)\r\n",
                       g_current_task->name ? g_current_task->name : "?",
                       g_current_task->priority);
    } else {
        kprintf_polled("  Context    : Handler / Kernel (MSP)\r\n");
    }

    kprintf_polled("  Stack Used : %s (frame=0x%08X, EXC_RETURN=0x%08X)\r\n",
                   from_psp ? "PSP" : "MSP",
                   (uint32_t)(uintptr_t)frame,
                   exc_return);

    kprintf_polled("\r\n  Stacked Registers:\r\n");
    kprintf_polled("    R0   = 0x%08X   R1   = 0x%08X\r\n", frame->r0,  frame->r1);
    kprintf_polled("    R2   = 0x%08X   R3   = 0x%08X\r\n", frame->r2,  frame->r3);
    kprintf_polled("    R12  = 0x%08X   LR   = 0x%08X\r\n", frame->r12, frame->lr);
    kprintf_polled("    PC   = 0x%08X   xPSR = 0x%08X\r\n", frame->pc,  frame->xpsr);

    kprintf_polled("\r\n  Fault Status Registers:\r\n");
    kprintf_polled("    CFSR  = 0x%08X\r\n", cfsr);
    kprintf_polled("    HFSR  = 0x%08X\r\n", hfsr);

    if (cfsr & CFSR_MMARVALID) {
        kprintf_polled("    MMFAR = 0x%08X\r\n", mmfar);
    } else {
        kprintf_polled("    MMFAR = <not valid>\r\n");
    }

    if (cfsr & CFSR_BFARVALID) {
        kprintf_polled("    BFAR  = 0x%08X\r\n", bfar);
    } else {
        kprintf_polled("    BFAR  = <not valid>\r\n");
    }

    kprintf_polled("\r\n");
    decode_cfsr(cfsr);
    decode_hfsr(hfsr);

    kprintf_polled("\r\n  Resolve PC with:\r\n");
    kprintf_polled("    arm-none-eabi-addr2line -e build/kernel.elf -f -p -i 0x%08X\r\n", frame->pc);
    kprintf_polled("  (If PC is bogus, check caller LR: 0x%08X)\r\n", frame->lr);
    kprintf_polled("==================================================\r\n");
    kprintf_polled("System halted.\r\n");

    __asm volatile("cpsid i" ::: "memory");
    for (;;) {
        __asm volatile("wfi");
    }
}