#include <stdint.h>
#include <stddef.h>
#include "uart.h"
#include "systick.h"
#include "kprintf.h"
#include "assert.h"
#include "task.h"
#include "sched.h"
#include "port.h"

/* Test global variables for Milestone 0 acceptance verification */
volatile uint32_t g_test_data = 0xDEADBEEFU; /* Stored in .data, initialized in flash */
volatile uint32_t g_test_bss = 0U;           /* Stored in .bss, zeroed at startup */

/* Pointer to ARM Cortex-M MPU Type Register */
#define MPU_TYPE (*((volatile uint32_t *)0xE000ED90U))

#define TASK_STACK_SIZE 512

/* Variable to store MPU_TYPE read result */
volatile uint32_t g_mpu_type = 0U;
volatile uint32_t g_checkpoint = 0U;

static uint32_t task_a_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t task_b_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t task_reg_test_stack[TASK_STACK_SIZE / sizeof(uint32_t)];

static tcb_t task_a_tcb;
static tcb_t task_b_tcb;
static tcb_t task_reg_test_tcb;

void milestone0_checkpoint(void)
{
    g_checkpoint = 1U;
}

static void task_a(void *arg)
{
    (void)arg;
    for (;;) {
        kprintf("Task A running (tick=%u)\r\n", systick_get_ticks());
        task_yield();
    }
}

static void task_b(void *arg)
{
    (void)arg;
    for (;;) {
        kprintf("Task B running (tick=%u)\r\n", systick_get_ticks());
        task_yield();
    }
}

static void task_reg_test(void *arg)
{
    (void)arg;
    for (;;) {  
        /* Load known sentinel values into callee-saved registers. */
        __asm volatile (
            "MOV R4, #0x44444444  \n"
            "MOV R5, #0x55555555  \n"
            "MOV R6, #0x66666666  \n"
            "MOV R8, #0x88888888  \n"
            "MOV R9, #0x99999999  \n"
            "MOV R10, #0xAAAAAAAA \n"
            "MOV R11, #0xBBBBBBBB \n"
            ::: "r4","r5","r6","r8","r9","r10","r11"
        );

        task_yield();   /* switch away — another task runs — then come back */

        /* Verify registers are unchanged after the switch. */
        uint32_t r4, r5, r6, r8;
        __asm volatile ("MOV %0, R4" : "=r"(r4));
        __asm volatile ("MOV %0, R5" : "=r"(r5));
        __asm volatile ("MOV %0, R6" : "=r"(r6));
        __asm volatile ("MOV %0, R8" : "=r"(r8));
        if (r4 == 0x44444444u && r5 == 0x55555555u && 
            r6 == 0x66666666u && r8 == 0x88888888u) {
            kprintf("REG TEST PASS: R4=0x%x R5=0x%x R6=0x%x R8=0x%x\r\n", r4, r5, r6, r8);
        } 
        else {
            kprintf("REG TEST FAIL: R4=0x%x R5=0x%x\r\n", r4, r5);
        }
        
        task_yield();
    }
}

int main(void)
{
    /* ---- 1. Init hardware ---- */
    uart0_init();
    systick_init();
    sched_init();

    uint32_t t0 = systick_get_ticks();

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
    uint32_t t1 = systick_get_ticks();
    /* Busy-wait for ~100 ms (not accurate in QEMU but functional) */
    volatile uint32_t i;
    for (i = 0; i < 500000UL; i++) { /* spin */ }
    uint32_t t2 = systick_get_ticks();
    kprintf("Ticks elapsed during spin: %u\r\n", t2 - t1);
    ASSERT(t1 > t0);    /* ticks must have advanced */
    kprintf("Overall elapsed Ticks: %u\r\n", t2 - t0);

    /* ---- 7. Deliberate ASSERT failure ---- */
    // kprintf("About to trigger deliberate ASSERT failure...\r\n");
    // ASSERT(1 == 2);     /* This MUST panic */

    kprintf("=== RTOS Kernel -- Milestone 2 ===\r\n");

    task_create(&task_a_tcb, task_a, NULL,
                task_a_stack, sizeof(task_a_stack), 1, "TaskA");
    task_create(&task_b_tcb, task_b, NULL,
                task_b_stack, sizeof(task_b_stack), 2, "TaskB");
    task_create(&task_reg_test_tcb, task_reg_test, NULL,
                task_reg_test_stack, sizeof(task_reg_test_stack), 3, "TaskRegTest");

    sched_add_task(&task_a_tcb);
    sched_add_task(&task_b_tcb);
    // sched_add_task(&task_reg_test_tcb);

    kprintf("[KERNEL] Starting scheduler with initial task: %s\r\n", task_a_tcb.name);

    /* Hand off to the first task — never returns. */
    port_start_scheduler(&task_a_tcb);

    /* Should never reach here */
    kprintf("ERROR: execution continued past panic!\r\n");
    for (;;) { }

    return 0;
}
