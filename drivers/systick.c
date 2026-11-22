#include "systick.h"
#include "port.h"
#include "task.h"
#include <stdint.h>

/* SysTick registers */
#define SYST_CSR  (*(volatile uint32_t *)0xE000E010UL)
#define SYST_RVR  (*(volatile uint32_t *)0xE000E014UL)
#define SYST_CVR  (*(volatile uint32_t *)0xE000E018UL)

/* CSR bits */
#define SYST_CSR_ENABLE    (1u << 0)   /* counter enable        */
#define SYST_CSR_TICKINT   (1u << 1)   /* exception on underflow */
#define SYST_CSR_CLKSOURCE (1u << 2)   /* 1 = processor clock   */

/* 12 MHz clock, 1 kHz tick rate → reload = (clock freq/tick rate) - 1 = 11999 */
// Meaning 1 tick  = 12000 CPU cycles
#define SYSTICK_RELOAD 11999UL

/* Global tick counter — volatile because it is written in the ISR
   and read in thread context */
static volatile uint32_t g_tick_count = 0;

void systick_init(void)
{
    SYST_CSR = 0;              /* disable during setup     */
    SYST_RVR = SYSTICK_RELOAD; /* set reload value         */
    SYST_CVR = 0;              /* clear current value      */

    /* Enable counter, enable interrupt, use processor clock */
    SYST_CSR = SYST_CSR_ENABLE | SYST_CSR_TICKINT | SYST_CSR_CLKSOURCE;
}

uint32_t systick_get_ticks(void)
{
    return g_tick_count;    /* 32-bit read is atomic on Cortex-M */
}

void SysTick_Handler(void)
{
    g_tick_count++;

    /* Only trigger preemption if the scheduler has started and a task is running */
    if (g_current_task != (void *)0) {
        /* Request a PendSV exception for preemption */
        port_yield();
    }
}