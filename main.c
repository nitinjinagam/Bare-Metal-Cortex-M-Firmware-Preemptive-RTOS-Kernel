#include <stdint.h>
#include "uart.h"
#include "systick.h"
#include "kprintf.h"
#include "assert.h"

/* Test global variables for Milestone 0 acceptance verification */
volatile uint32_t g_test_data = 0xDEADBEEFU; /* Stored in .data, initialized in flash */
volatile uint32_t g_test_bss = 0U;           /* Stored in .bss, zeroed at startup */

/* Pointer to ARM Cortex-M MPU Type Register */
#define MPU_TYPE (*((volatile uint32_t *)0xE000ED90U))

/* Variable to store MPU_TYPE read result */
volatile uint32_t g_mpu_type = 0U;
volatile uint32_t g_checkpoint = 0U;

void milestone0_checkpoint(void)
{
    g_checkpoint = 1U;
}

int main(void)
{
    /* ---- 1. Init hardware ---- */
    uart0_init();
    systick_init();

    /* ---- 2. Banner ---- */
    kprintf("\r\n=== RTOS Kernel -- Milestone 1 ===\r\n");
    kprintf("UART: OK (115200 8N1)\r\n");
    kprintf("SysTick: running at 1 kHz\r\n");

    /* ---- 3. Data / BSS section check ---- */
    kprintf("g_test_data = 0x%x (expect 0xdeadbeef)\r\n", g_test_data);
    kprintf("g_test_bss  = 0x%x (expect 0x00000000)\r\n", g_test_bss);
    ASSERT(g_test_data == 0xDEADBEEFU);
    ASSERT(g_test_bss  == 0U);

    /* ---- 4. MPU check (Week 1 confirmation) ---- */
    uint32_t mpu_type = MPU_TYPE;
    kprintf("MPU_TYPE = 0x%x (%u regions)\r\n", mpu_type, (mpu_type >> 8) & 0xFFu);

    /* ---- 5. kprintf format string test ---- */
    kprintf("Formats: d=%d u=%u x=%x s=%s c=%c\r\n",
            -42, 42u, 0xABCDu, "hello", 'K');

    /* ---- 6. SysTick tick counter demo ---- */
    uint32_t t0 = systick_get_ticks();
    /* Busy-wait for ~100 ms (not accurate in QEMU but functional) */
    volatile uint32_t i;
    for (i = 0; i < 500000UL; i++) { /* spin */ }
    uint32_t t1 = systick_get_ticks();
    kprintf("Ticks elapsed during spin: %u\r\n", t1 - t0);
    ASSERT(t1 > t0);    /* ticks must have advanced */

    /* ---- 7. Deliberate ASSERT failure ---- */
    kprintf("About to trigger deliberate ASSERT failure...\r\n");
    ASSERT(1 == 2);     /* This MUST panic */

    /* Should never reach here */
    kprintf("ERROR: execution continued past panic!\r\n");
    for (;;) { }

    return 0;
}
