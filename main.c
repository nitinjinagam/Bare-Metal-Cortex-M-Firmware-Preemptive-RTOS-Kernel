#include "fault.h"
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

#define STACK_SIZE 1024
#define RUNNER_STACK_SIZE   1024
#define WORKER_STACK_SIZE   512
#define OVERFLOW_STACK_SIZE 512

/* Stacks & TCBs */
static uint32_t stack_runner[RUNNER_STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_worker[WORKER_STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_overflow[OVERFLOW_STACK_SIZE / sizeof(uint32_t)];

static tcb_t tcb_runner;
static tcb_t tcb_worker;
static tcb_t tcb_overflow;

/* Queue stress test storage */
#define Q_CAP   8u
#define Q_MSGS  200u

typedef struct {
    uint32_t seq;
    uint32_t checksum;
} test_msg_t;

/* ------------------------------------------------------------------ */
/*  Deliberate Fault Triggers                                         */
/* ------------------------------------------------------------------ */

/* 1. Null-pointer dereference -> MemManage (DACCVIOL, MMFAR=0) */
__attribute__((noinline)) static void fault_test_null_deref(void) {
    kprintf_polled("\r\n[TEST 1] Triggering NULL pointer dereference...\r\n");
    volatile uintptr_t addr = 0x00000000u;
    volatile uint32_t *ptr  = (volatile uint32_t *)addr;
    volatile uint32_t  val  = *ptr;
    (void)val;
}

/* 2. Divide by zero -> UsageFault (DIVBYZERO) */
__attribute__((noinline)) static void fault_test_div_zero(void) {
    kprintf_polled("\r\n[TEST 2] Triggering integer divide-by-zero...\r\n");
    volatile int32_t num = 42;
    volatile int32_t den = 0;
    volatile int32_t res = num / den;
    (void)res;
}

/* 3. Unaligned 32-bit access -> UsageFault (UNALIGNED) */
__attribute__((noinline)) static void fault_test_unaligned(void) {
    kprintf_polled("\r\n[TEST 3] Triggering unaligned 32-bit LDR...\r\n");
    static uint8_t buf[8] __attribute__((aligned(4))) = {1, 2, 3, 4, 5, 6, 7, 8};
    volatile uintptr_t addr = (uintptr_t)&buf[1];
    uint32_t val = 0u;
    /* Force a single 32-bit LDR so GCC cannot split into byte loads */
    __asm volatile("ldr %0, [%1]" : "=r"(val) : "r"(addr));
    (void)val;
}

/* 4. Execute from SRAM data -> MemManage (IACCVIOL via MPU XN=1) */
__attribute__((noinline)) static void fault_test_exec_data(void) {
    kprintf_polled("\r\n[TEST 4] Triggering execute-from-data (SRAM XN=1)...\r\n");
    /* 0x4770 = BX LR (valid Thumb opcode placed in .data) */
    static uint32_t data_code[2] = { 0x47704770u, 0x47704770u };
    void (*fn)(void) = (void (*)(void))((uintptr_t)data_code | 1u);
    fn();
}

/* 5. Stack overflow -> Canary / SP guard caught in sched_pick_next() */
__attribute__((noinline)) static void blow_stack_recursive(volatile uint32_t depth) {
    volatile uint32_t pad[8];
    for (uint32_t i = 0u; i < 8u; i++) {
        pad[i] = 0xBAD00000u + depth;
    }
    /* Yield on each frame so PendSV checks the canary right as stack_base[0] is hit */
    task_yield(); // since we are not removing the task from ready queue, the sched_pick_next picks the same task again. When PendSV is triggered, the stack pointer is saved at line 90 and when sched_pick_next picks the same task, it restores the stack pointer and we resume at line 91.
    blow_stack_recursive(depth + 1u);
    (void)pad[0];
}

/* 6. Bad function pointer (Thumb bit = 0) -> UsageFault (INVSTATE) */
__attribute__((noinline)) static void fault_test_bad_fn_ptr(void) {
    kprintf_polled("\r\n[TEST 6] Triggering bad function pointer (Thumb bit = 0)...\r\n");
    volatile uintptr_t bad_addr = (uintptr_t)fault_test_bad_fn_ptr & ~(uintptr_t)1u;  /* even address -> EPSR.T becomes 0 */
    void (*fn)(void) = (void (*)(void))bad_addr;
    fn();
}

/* 7. HardFault escalation -> disable UsageFault, trigger div-by-zero -> HFSR.FORCED */
__attribute__((noinline)) static void fault_test_hardfault_escalation(void) {
    kprintf_polled("\r\n[TEST 7] Disabling UsageFault to force HardFault escalation...\r\n");
    volatile uint32_t *shcsr = (volatile uint32_t *)0xE000ED24u;
    *shcsr &= ~(1u << 18); /* clear USGFAULTENA */
    __asm volatile("dsb" ::: "memory");
    __asm volatile("isb" ::: "memory");
    fault_test_div_zero();
}

/* ------------------------------------------------------------------ */
/*  Background Worker (exercises normal stack usage for HWM check)    */
/* ------------------------------------------------------------------ */

__attribute__((noinline)) static uint32_t use_some_stack(uint32_t n) {
    volatile uint32_t buf[12];
    for (uint32_t i = 0u; i < 12u; i++) {
        buf[i] = n + i;
    }
    return buf[5];
}

static void task_worker(void *arg) {
    (void)arg;
    uint32_t count = 0u;
    for (;;) {
        (void)use_some_stack(count++);
        task_delay(200);
    }
}

static volatile uint32_t g_trigger_overflow = 0u;

static void task_overflow_victim(void *arg) {
    (void)arg;
    while (!g_trigger_overflow) {
        task_delay(50);
    }
    kprintf_polled("\r\n[TEST 5] Overflowing 512-byte stack until canary trips...\r\n");
    blow_stack_recursive(0u);
}

static void print_hwm_report(void) {
    kprintf_polled("\r\n--- Stack High-Water-Mark Report ---\r\n");
    kprintf_polled("  %s peak_used = %u / %u bytes\r\n",
                   tcb_runner.name, task_stack_high_water_mark(&tcb_runner), tcb_runner.stack_size);
    kprintf_polled("  %s peak_used = %u / %u bytes\r\n",
                   tcb_worker.name, task_stack_high_water_mark(&tcb_worker), tcb_worker.stack_size);
    kprintf_polled("  %s peak_used = %u / %u bytes\r\n",
                   tcb_overflow.name, task_stack_high_water_mark(&tcb_overflow), tcb_overflow.stack_size);
}

static void print_menu(void) {
    kprintf_polled("\r\n=== Milestone 5: Robustness & Fault Test Menu ===\r\n");
    kprintf_polled("  [0] Print stack high-water marks (non-fatal)\r\n");
    kprintf_polled("  [1] Null dereference         -> MemManage (DACCVIOL, MMFAR=0)\r\n");
    kprintf_polled("  [2] Divide by zero           -> UsageFault (DIVBYZERO)\r\n");
    kprintf_polled("  [3] Unaligned access         -> UsageFault (UNALIGNED)\r\n");
    kprintf_polled("  [4] Execute from data        -> MemManage (IACCVIOL)\r\n");
    kprintf_polled("  [5] Stack overflow           -> Canary panic at context switch\r\n");
    kprintf_polled("  [6] Bad function pointer     -> UsageFault (INVSTATE)\r\n");
    kprintf_polled("  [7] HardFault escalation     -> HardFault (FORCED + DIVBYZERO)\r\n");
    kprintf_polled("Press key [0-7]: ");
}

static void run_selection(char choice) {
    switch (choice) {
        // prints the stack high-water-mark
        case '0': print_hwm_report(); break;
        // 
        case '1': fault_test_null_deref(); break;
        case '2': fault_test_div_zero(); break;
        case '3': fault_test_unaligned(); break;
        case '4': fault_test_exec_data(); break;
        case '5':
            g_trigger_overflow = 1u;
            for (;;) { task_delay(100); }
            break;
        case '6': fault_test_bad_fn_ptr(); break;
        case '7': fault_test_hardfault_escalation(); break;
        default:
            kprintf_polled("\r\nUnknown option '%c'\r\n", choice);
            break;
    }
}

static void task_fault_runner(void *arg) {
    (void)arg;

    /* Let Worker run at least once so its high-water mark is non-trivial */
    task_delay(20);

#ifdef FAULT_TEST_SELECT
    run_selection((char)('0' + FAULT_TEST_SELECT));
    for (;;) { task_delay(1000); }
#else
    print_menu();
    for (;;) {
        char ch = 0;
        if (uart0_getc(&ch) == 0) {
            kprintf_polled("%c\r\n", ch);
            run_selection(ch);
            print_menu();
        }
        task_delay(10);
    }
#endif
}

int main(void) {
    uart0_init();
    systick_init();
    fault_init();
    fault_enable_mpu_guards();
    sched_init();

    task_create(&tcb_runner, task_fault_runner, NULL, stack_runner, sizeof(stack_runner), 2, 5, "Runner");
    task_create(&tcb_worker, task_worker, NULL, stack_worker, sizeof(stack_worker), 3, 5, "Worker");
    task_create(&tcb_overflow, task_overflow_victim, NULL, stack_overflow, sizeof(stack_overflow), 1, 5, "Victim");

    sched_add_task(&tcb_runner);
    sched_add_task(&tcb_worker);
    sched_add_task(&tcb_overflow);

    port_start_scheduler(&tcb_runner);
    return 0;
}