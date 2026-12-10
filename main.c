#include "assert.h"
#include "kprintf.h"
#include "port.h"
#include "sched.h"
#include "systick.h"
#include "task.h"
#include "uart.h"
#include "mutex.h"
#include "sem.h"
#include "queue.h"
#include <stddef.h>
#include <stdint.h>

/* Test global variables for Milestone 0 acceptance verification */
volatile uint32_t g_test_data = 0xDEADBEEFU; /* Stored in .data, initialized in flash */
volatile uint32_t g_test_bss = 0U;           /* Stored in .bss, zeroed at startup */

/* Pointer to ARM Cortex-M MPU Type Register */
#define MPU_TYPE (*((volatile uint32_t *)0xE000ED90U))

#define STACK_SIZE 1024

/* Stacks & TCBs */
static uint32_t stack_coord[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_l[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_m[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_h[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_c[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_b[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_s[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_chain_a[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_prod[STACK_SIZE / sizeof(uint32_t)];
static uint32_t stack_cons[STACK_SIZE / sizeof(uint32_t)];

static tcb_t tcb_coord;
static tcb_t tcb_l;
static tcb_t tcb_m;
static tcb_t tcb_h;
static tcb_t tcb_chain_c;
static tcb_t tcb_chain_b;
static tcb_t tcb_chain_s;
static tcb_t tcb_chain_a;
static tcb_t tcb_prod;
static tcb_t tcb_cons;

/* Synchronization objects */
static mutex_t g_demo_mutex;
static mutex_t g_chain_m1;
static mutex_t g_chain_m2;

/* Queue stress test storage */
#define Q_CAP   8u
#define Q_MSGS  200u

typedef struct {
    uint32_t seq;
    uint32_t checksum;
} test_msg_t;

static test_msg_t g_q_storage[Q_CAP];
static queue_t    g_msg_queue;

/* Busy-wait helper (consumes CPU without sleeping, unlike task_delay) */
static void busy_spin_ticks(uint32_t ticks)
{
    uint32_t start = systick_get_ticks();
    while ((uint32_t)(systick_get_ticks() - start) < ticks) {
        /* spin */
    }
}

/* ================================================================== */
/*  Phases 1 & 2: Priority Inversion Demo (L, M, H)                    */
/* ================================================================== */

static volatile uint32_t g_h_wait_ms = 0;

static sem_t g_start_l;
static sem_t g_start_m;
static sem_t g_start_h;
static sem_t g_done_all;

static void pi_worker_l(void *arg)
{
    (void)arg;
    for (;;) {
        if(g_start_l.count == 0)
            kprintf("[L prio=%u] t=%u Being sent to g_start_l wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(),g_start_l.count);

        sem_take(&g_start_l, RTOS_WAIT_FOREVER);

        kprintf("[L prio=%u] t=%u locking mutex\r\n",
                g_current_task->priority, systick_get_ticks());
        mutex_lock(&g_demo_mutex, RTOS_WAIT_FOREVER);

        kprintf("[L prio=%u] t=%u acquired mutex, working 50 ms...\r\n",
                g_current_task->priority, systick_get_ticks());
        busy_spin_ticks(50);

        kprintf("[L prio=%u] t=%u unlocking mutex\r\n",
                g_current_task->priority, systick_get_ticks());
        mutex_unlock(&g_demo_mutex);

        kprintf("[L prio=%u] t=%u unlocked (restored prio=%u)\r\n",
                g_current_task->priority, systick_get_ticks(),
                g_current_task->priority);
        sem_give(&g_done_all);
    }
}

static void pi_worker_m(void *arg)
{
    (void)arg;
    for (;;) {
        if(g_start_m.count == 0)
            kprintf("[M prio=%u] t=%u Being sent to g_start_m wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(),g_start_m.count);
        
        sem_take(&g_start_m, RTOS_WAIT_FOREVER);
        
        kprintf("[M prio=%u] t=%u Executed! Being sent to delay list for 15 ticks \r\n",g_current_task->priority,systick_get_ticks());
        task_delay(15); /* wake after L holds mutex and H is blocked */

        kprintf("[M prio=%u] t=%u starting 400 ms CPU-bound work!\r\n",
                g_current_task->priority, systick_get_ticks());
        busy_spin_ticks(400);
        kprintf("[M prio=%u] t=%u finished CPU-bound work\r\n",
                g_current_task->priority, systick_get_ticks());
        sem_give(&g_done_all);
    }
}

static void pi_worker_h(void *arg)
{
    (void)arg;
    for (;;) {
        if(g_start_h.count == 0)
            kprintf("[H prio=%u] t=%u Being sent to g_start_h wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_start_h.count);
        
        sem_take(&g_start_h, RTOS_WAIT_FOREVER);

        kprintf("[H prio=%u] t=%u Executed! Being sent to delay list for 10 ticks \r\n",g_current_task->priority,systick_get_ticks());
        task_delay(10); /* wake while L holds mutex */

        uint32_t t_req = systick_get_ticks();
        kprintf("[H prio=%u] t=%u requesting mutex...\r\n",
                g_current_task->priority, t_req);
        mutex_lock(&g_demo_mutex, RTOS_WAIT_FOREVER);

        uint32_t t_got = systick_get_ticks();
        g_h_wait_ms = t_got - t_req;
        kprintf("[H prio=%u] t=%u GOT mutex! (waited %u ms)\r\n",
                g_current_task->priority, t_got, g_h_wait_ms);

        mutex_unlock(&g_demo_mutex);
        sem_give(&g_done_all);
    }
}

/* ================================================================== */
/*  Phase 3: Transitive Priority Inheritance (A -> B -> C + Spoiler S) */
/* ================================================================== */

static sem_t g_start_chain_c;
static sem_t g_start_chain_b;
static sem_t g_start_chain_s;
static sem_t g_start_chain_a;
static sem_t g_chain_done;

static void chain_worker_c(void *arg)
{
    (void)arg;
    if(g_start_chain_c.count == 0)
        kprintf("[C prio=%u] t=%u Being sent to g_start_chain_c wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_start_chain_c.count);

    sem_take(&g_start_chain_c, RTOS_WAIT_FOREVER);

    kprintf("[C prio=%u] t=%u locking M1\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_lock(&g_chain_m1, RTOS_WAIT_FOREVER);

    /* Work 60 ms: B blocks at +10ms (boosts C->3), A blocks at +20ms (boosts C->1),
     * Spoiler S (prio 2) wakes at +25ms and MUST NOT preempt C! */
    busy_spin_ticks(60);

    kprintf("[C prio=%u] t=%u unlocking M1 (should be boosted to prio=1!)\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_unlock(&g_chain_m1);

    kprintf("[C prio=%u] t=%u unlocked M1 (restored prio=%u)\r\n",
            g_current_task->priority, systick_get_ticks(),
            g_current_task->priority);
    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

static void chain_worker_b(void *arg)
{
    (void)arg;
    if(g_start_chain_b.count == 0)
        kprintf("[B prio=%u] t=%u Being sent to g_start_chain_b wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_start_chain_b.count);

    sem_take(&g_start_chain_b, RTOS_WAIT_FOREVER);

    kprintf("[B prio=%u] t=%u Executed! Being sent to delay list for 10 ticks \r\n",g_current_task->priority,systick_get_ticks());
    task_delay(10); /* wake while C holds M1 */

    kprintf("[B prio=%u] t=%u locking M2, then requesting M1...\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_lock(&g_chain_m2, RTOS_WAIT_FOREVER);
    mutex_lock(&g_chain_m1, RTOS_WAIT_FOREVER);

    kprintf("[B prio=%u] t=%u GOT M1, unlocking M1 & M2\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_unlock(&g_chain_m1);
    mutex_unlock(&g_chain_m2);

    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

static void chain_worker_a(void *arg)
{
    (void)arg;
    if(g_start_chain_a.count == 0)
        kprintf("[A prio=%u] t=%u Being sent to g_start_chain_a wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_start_chain_a.count);
    
    sem_take(&g_start_chain_a, RTOS_WAIT_FOREVER);
    
    kprintf("[A prio=%u] t=%u Executed! Being sent to delay list for 20 ticks \r\n",g_current_task->priority,systick_get_ticks());
    task_delay(20); /* wake while B holds M2 and waits on M1 */

    kprintf("[A prio=%u] t=%u requesting M2 (triggers A->B->C boost)...\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_lock(&g_chain_m2, RTOS_WAIT_FOREVER);

    kprintf("[A prio=%u] t=%u GOT M2 before Spoiler S!\r\n",
            g_current_task->priority, systick_get_ticks());
    mutex_unlock(&g_chain_m2);

    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

static void chain_spoiler_s(void *arg)
{
    (void)arg;
    if(g_start_chain_s.count == 0)
        kprintf("[S prio=%u] t=%u Being sent to g_start_chain_s wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_start_chain_s.count);
    
    sem_take(&g_start_chain_s, RTOS_WAIT_FOREVER);
    
    kprintf("[S prio=%u] t=%u Executed! Being sent to delay list for 25 ticks \r\n",g_current_task->priority,systick_get_ticks());
    task_delay(25); /* wake after A blocks — C must already be prio 1 (< 2) */

    kprintf("[S prio=%u] t=%u Spoiler S running (after C & A finished!)\r\n",
            g_current_task->priority, systick_get_ticks());
    sem_give(&g_chain_done);
    for (;;) {
        task_delay(10000);
    }
}

/* ================================================================== */
/*  Phase 5: Bounded Producer / Consumer Queue Stress Test             */
/* ================================================================== */

static sem_t g_start_queue;
static sem_t g_queue_done;

static void task_producer(void *arg)
{
    (void)arg;
    sem_take(&g_start_queue, RTOS_WAIT_FOREVER);

    for (uint32_t i = 0; i < Q_MSGS; i++) {
        test_msg_t msg = { .seq = i, .checksum = i ^ 0xA5A5A5A5u };
        rtos_err_t err = queue_send(&g_msg_queue, &msg, RTOS_WAIT_FOREVER);
        ASSERT(err == RTOS_OK);
        if ((i % 25u) == 0u) {
            task_delay(2); /* vary timing so queue empties & refills */
        }
    }
    kprintf("[PROD] Sent all %u messages\r\n", Q_MSGS);
    sem_give(&g_queue_done);
    for (;;) {
        task_delay(10000);
    }
}

static void task_consumer(void *arg)
{
    (void)arg;
    uint32_t lost = 0, dup = 0, bad_csum = 0;
    static uint8_t seen[Q_MSGS];

    sem_take(&g_start_queue, RTOS_WAIT_FOREVER);

    for (uint32_t k = 0; k < Q_MSGS; k++) {
        test_msg_t msg;
        rtos_err_t err = queue_recv(&g_msg_queue, &msg, RTOS_WAIT_FOREVER);
        ASSERT(err == RTOS_OK);

        if (msg.seq >= Q_MSGS || msg.checksum != (msg.seq ^ 0xA5A5A5A5u)) {
            bad_csum++;
        } else if (seen[msg.seq] != 0u) {
            dup++;
        } else {
            seen[msg.seq] = 1u;
        }
        if ((k % 15u) == 0u) {
            task_delay(3); /* slower consumer forces queue-full blocking */
        }
    }

    for (uint32_t i = 0; i < Q_MSGS; i++) {
        if (seen[i] == 0u) {
            lost++;
        }
    }

    kprintf("[QUEUE TEST] received=%u lost=%u dup=%u bad_csum=%u -> %s\r\n",
            Q_MSGS, lost, dup, bad_csum,
            (lost == 0u && dup == 0u && bad_csum == 0u) ? "PASS" : "FAIL");
    sem_give(&g_queue_done);
    for (;;) {
        task_delay(10000);
    }
}

/* ================================================================== */
/*  Coordinator Task (runs all phases cleanly in sequence)             */
/* ================================================================== */

static void run_pi_phase(const char *label, uint8_t enable_pi)
{
    kprintf("\r\n--- %s (inherit_prio=%u) ---\r\n", label, enable_pi);
    mutex_init_ex(&g_demo_mutex, enable_pi);

    sem_give(&g_start_l);
    sem_give(&g_start_m);
    sem_give(&g_start_h);

    kprintf("[Co-ord prio=%u] t=%u Gave signals to tasks L,M,H for phase %s\r\n",g_current_task->priority,systick_get_ticks(),label);

    for (int i = 0; i < 3; i++) {
        if(g_done_all.count == 0)
            kprintf("[Co-ord prio=%u] t=%u Being sent to g_done_all wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_done_all.count);

        sem_take(&g_done_all, RTOS_WAIT_FOREVER);
    }
}

static void run_transitive_pi_phase(void)
{
    kprintf("\r\n--- PHASE 3: Transitive Priority Inheritance (A -> B -> C) ---\r\n");
    mutex_init(&g_chain_m1);
    mutex_init(&g_chain_m2);

    sem_give(&g_start_chain_c);
    sem_give(&g_start_chain_b);
    sem_give(&g_start_chain_s);
    sem_give(&g_start_chain_a);

    kprintf("[Co-ord prio=%u] t=%u Gave signals to tasks C,B,S,A for phase 3\r\n",g_current_task->priority,systick_get_ticks());

    for (int i = 0; i < 4; i++) {
        if(g_chain_done.count == 0)
            kprintf("[Co-ord prio=%u] t=%u Being sent to g_chain_done wait list as count is=%u\r\n",g_current_task->priority,systick_get_ticks(), g_chain_done.count);

        sem_take(&g_chain_done, RTOS_WAIT_FOREVER);
    }
}

static void task_coordinator(void *arg)
{
    (void)arg;

    /* 1. Without Priority Inheritance */
    run_pi_phase("PHASE 1: WITHOUT Priority Inheritance", 0);
    uint32_t wait_no_pi = g_h_wait_ms;

    /* 2. With Priority Inheritance */
    run_pi_phase("PHASE 2: WITH Priority Inheritance", 1);
    uint32_t wait_with_pi = g_h_wait_ms;

    kprintf("\r\n[SUMMARY] H wait without PI = %u ms | H wait with PI = %u ms\r\n",
            wait_no_pi, wait_with_pi);

    /* 3. Transitive Priority Inheritance (A -> B -> C chain) */
    run_transitive_pi_phase();

    /* 4. Timeout & Negative Return Code Smoke Checks */
    kprintf("\r\n--- PHASE 4: Timeout & Negative Checks ---\r\n");
    sem_t tmp_sem;
    sem_init(&tmp_sem, 0, 1);
    uint32_t t0 = systick_get_ticks();
    rtos_err_t e1 = sem_take(&tmp_sem, 25);
    uint32_t t1 = systick_get_ticks();
    rtos_err_t e2 = mutex_unlock(&g_demo_mutex); /* not owner! */
    kprintf("[NEG] sem_take timeout=%d elapsed=%u ms | non-owner unlock=%d\r\n",
            (int)e1, (t1 - t0), (int)e2);
    ASSERT(e1 == RTOS_ERR_TIMEOUT);
    ASSERT(e2 == RTOS_ERR_NOT_OWNER);

    /* 5. Bounded Queue Stress Test */
    kprintf("\r\n--- PHASE 5: Bounded Queue Stress Test (%u msgs) ---\r\n", Q_MSGS);
    sem_give(&g_start_queue);
    sem_give(&g_start_queue);
    sem_take(&g_queue_done, RTOS_WAIT_FOREVER);
    sem_take(&g_queue_done, RTOS_WAIT_FOREVER);

    kprintf("\r\n=== MILESTONE 4 ALL DEMOS COMPLETE ===\r\n");
    for (;;) {
        task_delay(1000);
    }
}

int main(void)
{
    uart0_init();
    systick_init();
    sched_init();

    kprintf("\r\n========================================\r\n");
    kprintf("  RTOS Kernel -- Milestone 4: Sync & PI\r\n");
    kprintf("========================================\r\n\r\n");

    sem_init(&g_start_l, 0, 1);
    sem_init(&g_start_m, 0, 1);
    sem_init(&g_start_h, 0, 1);
    sem_init(&g_done_all, 0, 3);
    sem_init(&g_start_chain_c, 0, 1);
    sem_init(&g_start_chain_b, 0, 1);
    sem_init(&g_start_chain_s, 0, 1);
    sem_init(&g_start_chain_a, 0, 1);
    sem_init(&g_chain_done, 0, 4);
    sem_init(&g_start_queue, 0, 2);
    sem_init(&g_queue_done, 0, 2);
    queue_init(&g_msg_queue, g_q_storage, sizeof(test_msg_t), Q_CAP);

    task_create(&tcb_coord,   task_coordinator, NULL, stack_coord,   sizeof(stack_coord),   0, 5, "Coord");
    task_create(&tcb_h,       pi_worker_h,      NULL, stack_h,       sizeof(stack_h),       1, 5, "High");
    task_create(&tcb_m,       pi_worker_m,      NULL, stack_m,       sizeof(stack_m),       3, 5, "Med");
    task_create(&tcb_l,       pi_worker_l,      NULL, stack_l,       sizeof(stack_l),       5, 5, "Low");
    task_create(&tcb_chain_a, chain_worker_a,   NULL, stack_chain_a, sizeof(stack_chain_a), 1, 5, "ChainA");
    task_create(&tcb_chain_s, chain_spoiler_s,  NULL, stack_chain_s, sizeof(stack_chain_s), 2, 5, "SpoilerS");
    task_create(&tcb_chain_b, chain_worker_b,   NULL, stack_chain_b, sizeof(stack_chain_b), 3, 5, "ChainB");
    task_create(&tcb_chain_c, chain_worker_c,   NULL, stack_chain_c, sizeof(stack_chain_c), 5, 5, "ChainC");
    task_create(&tcb_prod,    task_producer,    NULL, stack_prod,    sizeof(stack_prod),    2, 5, "Prod");
    task_create(&tcb_cons,    task_consumer,    NULL, stack_cons,    sizeof(stack_cons),    2, 5, "Cons");

    sched_add_task(&tcb_coord);
    sched_add_task(&tcb_h);
    sched_add_task(&tcb_m);
    sched_add_task(&tcb_l);
    sched_add_task(&tcb_chain_a);
    sched_add_task(&tcb_chain_s);
    sched_add_task(&tcb_chain_b);
    sched_add_task(&tcb_chain_c);
    sched_add_task(&tcb_prod);
    sched_add_task(&tcb_cons);

    port_start_scheduler(&tcb_coord);
    return 0;
}
