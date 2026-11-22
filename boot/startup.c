#include <stdint.h>

/* Symbols exported by linker script */
extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;

/* Main application entry point */
extern int main(void);

/* External interrupt handlers */
extern void UART0_IRQHandler(void);
extern void SysTick_Handler(void);
extern void SVC_Handler(void);

/* Default exception / interrupt handler */
void Default_Handler(void)
{
    while (1) {
        __asm volatile("nop");
    }
}

/* Reset Handler - entry point upon CPU reset */
void Reset_Handler(void)
{
    /* Copy .data segment from Flash (LMA) to RAM (VMA) */
    uint32_t *src = &_sidata;
    uint32_t *dst = &_sdata;
    while (dst < &_edata) {
        *dst++ = *src++;
    }

    /* Zero out .bss segment in RAM */
    dst = &_sbss;
    while (dst < &_ebss) {
        *dst++ = 0U;
    }

    /* Call main */
    (void)main();

    /* Infinite loop if main returns */
    while (1) {
        __asm volatile("wfi");
    }
}

/* Cortex-M3 Core Exception Handlers (weak aliases to Default_Handler) */

/*
System Exceptions:
16 entries (Initial Main Stack Pointer (MSP) stack pointer + 15 architectural Cortex-M exception vectors).

External Interrupts:
Cortex-M3 architecture specifies support for up to 240 external IRQs.
TI Stellaris LM3S6965 microcontroller hardware implements 43 external interrupts.
Keeping 64 interrupts just in case.

IRQ number is the index of the interrupt service routine of the hardware interrupt in the interrupt vector table. It is always relative to the no of software interrupts.

For Cortex-M, IRQ number = index of the interrupt service routine - 16
*/

void NMI_Handler(void)        __attribute__((weak, alias("Default_Handler")));
void HardFault_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void MemManage_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void BusFault_Handler(void)   __attribute__((weak, alias("Default_Handler")));
void UsageFault_Handler(void) __attribute__((weak, alias("Default_Handler")));
void DebugMon_Handler(void)   __attribute__((weak, alias("Default_Handler")));
// Actual definition for the PendSV_Handler is in arch/cortex-m/context_switch.S and 
// the linker automatically finds a stronger alias and links it to the implemenation
void PendSV_Handler(void)     __attribute__((weak, alias("Default_Handler"))); 
void IRQ0_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ1_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ2_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ3_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ4_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ6_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ7_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ8_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ9_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ10_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ11_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ12_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ13_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ14_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ15_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ16_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ17_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ18_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ19_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ20_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ21_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ22_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ23_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ24_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ25_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ26_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ27_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ28_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ29_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ30_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ31_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ32_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ33_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ34_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ35_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ36_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ37_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ38_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ39_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ40_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ41_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ42_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ43_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ44_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ45_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ46_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ47_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ48_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ49_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ50_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ51_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ52_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ53_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ54_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ55_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ56_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ57_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ58_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ59_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ60_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ61_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ62_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 
void IRQ63_Handler(void)      __attribute__((weak, alias("Default_Handler"))); 

/* Vector Table Type Definition */
typedef void (*const vector_table_entry_t)(void);

/* Vector Table placed in .isr_vector section */
__attribute__((section(".isr_vector"), used))
const vector_table_entry_t g_vector_table[] = {
    (vector_table_entry_t)&_estack,         /* Top of Stack (Initial Main Stack Pointer (MSP)) */
    Reset_Handler,                          /* Reset Handler */
    NMI_Handler,                            /* NMI Handler */
    HardFault_Handler,                      /* Hard Fault Handler */
    MemManage_Handler,                      /* MPU Fault Handler */
    BusFault_Handler,                       /* Bus Fault Handler */
    UsageFault_Handler,                     /* Usage Fault Handler */
    0,                                      /* Reserved */
    0,                                      /* Reserved */
    0,                                      /* Reserved */
    0,                                      /* Reserved */
    SVC_Handler,                            /* SVCall Handler */
    DebugMon_Handler,                       /* Debug Monitor Handler */
    0,                                      /* Reserved */
    PendSV_Handler,                         /* PendSV Handler (Pendable Service Call , pendable means maskable)*/
    SysTick_Handler,                         /* SysTick Handler */
    IRQ0_Handler,                            /* IRQ 0: GPIO Port A */
    IRQ1_Handler,                            /* IRQ 1: GPIO Port B */
    IRQ2_Handler,                            /* IRQ 2: GPIO Port C */
    IRQ3_Handler,                            /* IRQ 3: GPIO Port D */
    IRQ4_Handler,                            /* IRQ 4: GPIO Port E */
    UART0_IRQHandler,                        /* IRQ 5: UART0 RX */
    IRQ6_Handler,                            /* IRQ6 Handler */
    IRQ7_Handler,                            /* IRQ7 Handler */
    IRQ8_Handler,                            /* IRQ8 Handler */
    IRQ9_Handler,                            /* IRQ9 Handler */
    IRQ10_Handler,                           /* IRQ10 Handler */
    IRQ11_Handler,                           /* IRQ11 Handler */
    IRQ12_Handler,                           /* IRQ12 Handler */
    IRQ13_Handler,                           /* IRQ13 Handler */
    IRQ14_Handler,                           /* IRQ14 Handler */
    IRQ15_Handler,                           /* IRQ15 Handler */
    IRQ16_Handler,                           /* IRQ16_Handler */
    IRQ17_Handler,                           /* IRQ17_Handler */
    IRQ18_Handler,                           /* IRQ18_Handler */
    IRQ19_Handler,                           /* IRQ19_Handler */
    IRQ20_Handler,                           /* IRQ20_Handler */
    IRQ21_Handler,                           /* IRQ21_Handler */
    IRQ22_Handler,                           /* IRQ22_Handler */
    IRQ23_Handler,                           /* IRQ23_Handler */
    IRQ24_Handler,                           /* IRQ24_Handler */
    IRQ25_Handler,                           /* IRQ25_Handler */
    IRQ26_Handler,                           /* IRQ26_Handler */
    IRQ27_Handler,                           /* IRQ27_Handler */
    IRQ28_Handler,                           /* IRQ28_Handler */
    IRQ29_Handler,                           /* IRQ29_Handler */
    IRQ30_Handler,                           /* IRQ30_Handler */
    IRQ31_Handler,                           /* IRQ31_Handler */
    IRQ32_Handler,                           /* IRQ32_Handler */
    IRQ33_Handler,                           /* IRQ33_Handler */
    IRQ34_Handler,                           /* IRQ34_Handler */
    IRQ35_Handler,                           /* IRQ35_Handler */
    IRQ36_Handler,                           /* IRQ36_Handler */
    IRQ37_Handler,                           /* IRQ37_Handler */
    IRQ38_Handler,                           /* IRQ38_Handler */
    IRQ39_Handler,                           /* IRQ39_Handler */
    IRQ40_Handler,                           /* IRQ40_Handler */
    IRQ41_Handler,                           /* IRQ41_Handler */
    IRQ42_Handler,                           /* IRQ42_Handler */
    IRQ43_Handler,                           /* IRQ43_Handler */
    IRQ44_Handler,                           /* IRQ44_Handler */
    IRQ45_Handler,                           /* IRQ45_Handler */
    IRQ46_Handler,                           /* IRQ46_Handler */
    IRQ47_Handler,                           /* IRQ47_Handler */
    IRQ48_Handler,                           /* IRQ48_Handler */
    IRQ49_Handler,                           /* IRQ49_Handler */
    IRQ50_Handler,                           /* IRQ50_Handler */
    IRQ51_Handler,                           /* IRQ51_Handler */
    IRQ52_Handler,                           /* IRQ52_Handler */
    IRQ53_Handler,                           /* IRQ53_Handler */
    IRQ54_Handler,                           /* IRQ54_Handler */
    IRQ55_Handler,                           /* IRQ55_Handler */
    IRQ56_Handler,                           /* IRQ56_Handler */
    IRQ57_Handler,                           /* IRQ57_Handler */
    IRQ58_Handler,                           /* IRQ58_Handler */
    IRQ59_Handler,                           /* IRQ59_Handler */
    IRQ60_Handler,                           /* IRQ60_Handler */
    IRQ61_Handler,                           /* IRQ61_Handler */
    IRQ62_Handler,                           /* IRQ62_Handler */
    IRQ63_Handler                            /* IRQ63_Handler */
};
