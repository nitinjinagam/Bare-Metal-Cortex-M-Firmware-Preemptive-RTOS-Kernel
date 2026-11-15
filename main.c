#include <stdint.h>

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
    /* Verify and modify test variables */
    g_test_bss = 0xCAFEBABE;
    g_test_data += 1U; /* becomes 0xDEADBEF0 */

    /* Week 1 check: Read MPU_TYPE to check if MPU is present on QEMU lm3s6965evb */
    g_mpu_type = MPU_TYPE;

    /* Milestone 0 verification checkpoint */
    milestone0_checkpoint();

    /* Loop forever */
    while (1) {
        __asm volatile("nop");
    }

    return 0;
}
