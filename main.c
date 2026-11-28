#include "kprintf.h"
#include "port.h"
#include "sched.h"
#include "systick.h"
#include "task.h"
#include "uart.h"
#include <stddef.h>
#include <stdint.h>

/* Test global variables for Milestone 0 acceptance verification */
volatile uint32_t g_test_data = 0xDEADBEEFU; /* Stored in .data, initialized in flash */
volatile uint32_t g_test_bss = 0U;           /* Stored in .bss, zeroed at startup */

/* Pointer to ARM Cortex-M MPU Type Register */
#define MPU_TYPE (*((volatile uint32_t *)0xE000ED90U))

#define TASK_STACK_SIZE 512

static uint32_t high_a_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t high_b_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t mid_a_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t mid_b_stack[TASK_STACK_SIZE / sizeof(uint32_t)];
static uint32_t low_stack[TASK_STACK_SIZE / sizeof(uint32_t)];

static tcb_t high_a_tcb;
static tcb_t high_b_tcb;
static tcb_t mid_a_tcb;
static tcb_t mid_b_tcb;
static tcb_t low_tcb;

/*  Task Functions */
static void task_high_a(void *arg) {
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[HIGH-A  prio=1] tick=%u count=%u\r\n", systick_get_ticks(), count++);
        task_delay(500); /* sleep 500 ticks = 500 ms . For us 1tick = 1ms as clk freq is set to 1khz */
    }
}

static void task_high_b(void *arg) {
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[HIGH-B  prio=1] tick=%u count=%u\r\n", systick_get_ticks(), count++);
        task_delay(500); /* sleep 500 ms */
    }
}

static void task_mid_a(void *arg) {
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[MID-A prio=3] tick=%u count=%u\r\n", systick_get_ticks(), count++);
        task_delay(200); /* sleep 200 ms */
    }
}

static void task_mid_b(void *arg) {
    (void)arg;
    uint32_t count = 0;
    for (;;) {
        kprintf("[MID-B prio=3] tick=%u count=%u\r\n", systick_get_ticks(), count++);
        task_delay(200); /* sleep 200 ms */
    }
}

static void task_low(void *arg) {
    (void)arg;
    uint32_t count = 0;
    uint32_t last_print = 0;
    for (;;) {
        uint32_t now = systick_get_ticks();
        /* Print roughly every 100 ticks to avoid flooding UART */
        if (now - last_print >= 100) {
            kprintf("[LOW   prio=5] tick=%u count=%u (busy loop)\r\n", now, count++);
            last_print = now;
        }
    }
}

int main(void) {
    /* ---- 1. Init hardware ---- */
    uart0_init();
    systick_init();
    sched_init();

    kprintf("\r\n========================================\r\n");
    kprintf("  RTOS Kernel -- Milestone 3: Scheduler\r\n");
    kprintf("========================================\r\n\r\n");

    task_create(&high_a_tcb, task_high_a, NULL, high_a_stack, sizeof(high_a_stack), 1, 5, "High-A");

    task_create(&high_b_tcb, task_high_b, NULL, high_b_stack, sizeof(high_b_stack), 1, 5, "High-B");

    task_create(&mid_a_tcb, task_mid_a, NULL, mid_a_stack, sizeof(mid_a_stack), 3, 5, "Mid-A");

    task_create(&mid_b_tcb, task_mid_b, NULL, mid_b_stack, sizeof(mid_b_stack), 3, 5, "Mid-B");

    task_create(&low_tcb, task_low, NULL, low_stack, sizeof(low_stack), 5, 5, "Low");

    sched_add_task(&high_a_tcb);
    sched_add_task(&high_b_tcb);
    sched_add_task(&mid_a_tcb);
    sched_add_task(&mid_b_tcb);
    sched_add_task(&low_tcb);

    kprintf("\r\n[KERNEL] Starting scheduler...\r\n\r\n");
    port_start_scheduler(&high_a_tcb);

    return 0;
}
