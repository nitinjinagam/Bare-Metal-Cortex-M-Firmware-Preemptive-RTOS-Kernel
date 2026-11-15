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
void NMI_Handler(void)        __attribute__((weak, alias("Default_Handler")));
void HardFault_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void MemManage_Handler(void)  __attribute__((weak, alias("Default_Handler")));
void BusFault_Handler(void)   __attribute__((weak, alias("Default_Handler")));
void UsageFault_Handler(void) __attribute__((weak, alias("Default_Handler")));
void SVC_Handler(void)        __attribute__((weak, alias("Default_Handler")));
void DebugMon_Handler(void)   __attribute__((weak, alias("Default_Handler")));
void PendSV_Handler(void)     __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void)    __attribute__((weak, alias("Default_Handler")));

/* Vector Table Type Definition */
typedef void (*const vector_table_entry_t)(void);

/* Vector Table placed in .isr_vector section */
__attribute__((section(".isr_vector"), used))
const vector_table_entry_t g_vector_table[] = {
    (vector_table_entry_t)&_estack,         /* Top of Stack (Initial MSP) */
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
    PendSV_Handler,                         /* PendSV Handler */
    SysTick_Handler                         /* SysTick Handler */
};
