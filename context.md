# Project Context: Bare-Metal Cortex-M RTOS from Scratch

> Prepared for Nitin Jinagam · November 2026

---

## 1. Core Goal

Build a preemptive RTOS kernel for ARM Cortex-M running entirely in QEMU.  
**No vendor HAL, no CMSIS drivers, no FreeRTOS.**

Write everything from scratch:
- Startup code & linker script
- UART and SysTick drivers
- Context switch in assembly
- Scheduler, synchronization primitives, fault handlers
- ARINC 653-style time and memory partitioning
- Certification-style engineering: numbered requirements, traced tests, measured coverage

**The goal:** Be able to say truthfully — *"I know what happens between the reset vector and the first task running, and what happens inside a context switch"* — and have a public repository that proves it.

---

## 2. Why This Project

| Target Employer | What It Demonstrates |
|----------------|----------------------|
| Chipset cos (Qualcomm, AMD, Nvidia) | Boot flow, interrupts, linker scripts, memory maps, register-level drivers, debugging without a UI |
| Aerospace (Collins and similar) | ARINC 653 partitioning, determinism, no dynamic alloc after init, requirements traceability, structural coverage |
| Complements Aptiv work | Resume shows multithreading/memory debugging in production; this shows the layer underneath |

---

## 3. Scope

### In Scope
- Cortex-M boot, vector table, linker script, C runtime init
- Polled and interrupt-driven UART, SysTick timebase
- Preemptive priority scheduler with round-robin among equal priorities
- Counting semaphore, mutex with priority inheritance, fixed-size message queue
- Stack overflow detection, HardFault and MemManage decoding, panic dump
- ARINC 653-style partitioning: fixed major frame, per-partition time windows, MPU-enforced memory isolation
- Host-side unit tests for portable logic, coverage measurement, CI that boots in QEMU

### Non-Goals (do not get distracted)
- SMP, networking, filesystems, dynamic loading, tickless idle, FP context saving
- Matching any existing RTOS API — design your own small, clean API
- Real hardware — everything runs in QEMU

---

## 4. Environment & Tooling

| Tool | Purpose |
|------|---------|
| `arm-none-eabi-gcc`, `arm-none-eabi-gdb`, binutils | Cross-compilation & debugging |
| CMake + Ninja | Build system |
| `qemu-system-arm` | Emulator |
| GCC/Clang + Unity or GoogleTest + gcov/lcov | Host-side unit tests & coverage |
| cppcheck, clang-tidy, `-Wall -Wextra -Werror` | Static analysis |
| GitHub Actions | CI |

### QEMU Machine Selection
- **Start:** `-machine lm3s6965evb` (Cortex-M3) for Milestones 0–5
- **MPU check in Week 1:** Read `MPU_TYPE` at `0xE000ED90`
  - If non-zero → lm3s6965evb is fine for Milestone 6 too
  - If zero → switch to `-machine mps2-an386` (Cortex-M4) and re-point UART driver
- **Decide in week 1, not week 6.**

### Debug Loop
```
qemu-system-arm -machine <m> -kernel build/kernel.elf -nographic -semihosting-config enable=on -S -gdb tcp::1234
arm-none-eabi-gdb build/kernel.elf
(gdb) target remote :1234
```

### Measurement Honesty
- QEMU is **not** cycle-accurate
- Report **emulated instruction counts** only (use `-icount` + `libinsn` TCG plugin)
- Never say "cycles" for something not actually measured

---

## 5. Repository Layout

```
boot/               startup.c (vector table, Reset_Handler), linker.ld
arch/cortex-m/      context_switch.S, port.c, fault.c, mpu.c
kernel/             task.c, sched.c, list.c, sem.c, mutex.c, queue.c, partition.c, time.c
drivers/            uart.c, systick.c
lib/                kprintf.c, ringbuf.c, assert.c
tests/host/         unit tests: list, ring buffer, queue, scheduler logic
tests/qemu/         expected UART logs + runner script
docs/               requirements.md, traceability.md, architecture.md, memory-map.md, diagrams
.github/workflows/  ci.yml
```

**Golden Rule:** Everything in `kernel/` and `lib/` must be **architecture-independent C** that compiles and unit-tests on the host. All Cortex-M specifics live in `arch/`. This is what makes host-side coverage possible.

---

## Build Commands:

Configue Command: cmake -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE="cmake/arm-none-eabi.cmake" -DCMAKE_MAKE_PROGRAM="C:/ProgramData/chocolatey/bin/ninja.exe"

Build command: cmake --build build

## 6. Milestones

**~8 weeks at 8–10 hours/week. Do not advance until the acceptance test passes.**

### Milestone 0 — Week 1: Boot to main ✅ (COMPLETED)
**Status:** Completed, verified, and committed (`f05feac`).

**What Was Built:**
- **Linker script (`boot/linker.ld`)**:
  - Configured for TI Stellaris LM3S6965 (Cortex-M3) under QEMU: Flash 256 KB (`0x00000000`), SRAM 64 KB (`0x20000000`).
  - Exported standard runtime symbols: `_stext`, `_etext`, `_sidata` (Flash LMA), `_sdata`, `_edata` (RAM VMA), `_sbss`, `_ebss`, and `_estack` (`0x20010000`, top of RAM).
  - Reserved a dedicated 16 KB static task stack section (`.task_stacks`) for future scheduler milestones.
  - Added a 2 KB MSP stack space assertion check (`_min_stack_size`).
- **Vector table & Startup (`boot/startup.c`)**:
  - Constructed the vector table placed in `.isr_vector` at address `0x00000000`:
    - Word 0: Initial MSP (`0x20010000`).
    - Word 1: `Reset_Handler` with Thumb bit set (`0x00000049`).
    - Core exceptions (HardFault, MemManage, BusFault, UsageFault, SVC, PendSV, SysTick) weakly bound to `Default_Handler`.
  - Implemented `Reset_Handler`:
    - Copies initialized `.data` from Flash LMA to RAM VMA.
    - Zeroes `.bss` in RAM.
    - Branches to `main()`.
- **Application entry point (`main.c`)**:
  - Global `g_test_data` initialized to `0xDEADBEEF` (stored in `.data`).
  - Global `g_test_bss` initialized to `0` (stored in `.bss`).
  - Runtime modifications verify read/write access.
  - Week 1 MPU probe: reads `MPU_TYPE` register at `0xE000ED90`.
- **Build System (`CMakeLists.txt`, `cmake/arm-none-eabi.cmake`)**:
  - Cross-compilation for Cortex-M3 (`-mcpu=cortex-m3 -mthumb -mfloat-abi=soft -O0 -g3 -ffreestanding -nostdlib`).
  - Automated generation of `kernel.elf`, `kernel.bin`, and memory map `kernel.map`.

**How We Achieved and Verified It:**
- Created an automated integration test script (`tests/qemu/test_milestone0.py`) paired with a GDB batch command script (`tests/qemu/m0_gdb.cmd`).
- Launched `qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic -s -S`.
- Attached `arm-none-eabi-gdb` and verified:
  1. Breakpoint at `Reset_Handler` hits on CPU reset (`$pc = 0x4e`, `$sp = 0x2000fff0`).
  2. Stepped into `main`: `g_test_data == 0xDEADBEEF` and `g_test_bss == 0x00000000`.
  3. Execution to checkpoint: `g_test_data == 0xDEADBEF0` and `g_test_bss == 0xCAFEBABE`.
  4. **Week 1 MPU Check**: `MPU_TYPE` read `0x00000800` (8 hardware regions supported). Confirms `lm3s6965evb` fully supports the MPU under QEMU, validating machine selection for all milestones through ARINC 653 partitioning.
- Logged verification report in `docs/milestone0_report.md`.

**Key Learning:** Why initialized data requires separate LMA (Load Memory Address in Flash) and VMA (Virtual/Execution Memory Address in RAM), why the hardware loads SP directly from vector table offset 0 before executing the reset vector, and how Cortex-M enforces Thumb mode via bit 0 of handler addresses.

---

### Milestone 1 — Week 2: UART, SysTick, panic
**Build:**
- UART driver: init, polled TX, interrupt-driven RX/TX with ring buffer (from register description)
- `kprintf` supporting `%d %u %x %s %c` — no malloc, no libc printf
- SysTick at 1 kHz with global tick counter
- `panic()` printing message + file + line, then halt. `ASSERT()` built on it.
### Milestone 1 — Week 2: UART, SysTick, panic ✅ (COMPLETED)
**Status:** Completed, verified, and running on QEMU.

**Acceptance:**
- Output appears over UART in QEMU
- Ticks increment at expected rate relative to QEMU's clock
- Deliberate assert failure prints and halts
**What Was Built:**
- **Generic Lock-Free Ring Buffer (`lib/ringbuf.h`, `lib/ringbuf.c`)**:
  - Power-of-2 sized byte ring buffer using fast bitwise masking (`head & mask`) avoiding runtime division/modulo.
  - Natural unsigned 32-bit integer arithmetic wraparound for `head` and `tail` ensuring correct differential calculation (`head - tail`) across 32-bit counter overflow boundaries.
- **UART Driver (`drivers/uart.h`, `drivers/uart.c`)**:
  - Implemented register-level driver for Stellaris LM3S6965 UART0 (`0x4000C000`) without vendor libraries.
  - Configured baud rate (115200 8N1 at 16 MHz system clock: `IBRD = 6`, `FBRD = 33`, `LCRH = 8 bits, FIFOs enabled`).
  - Polled TX fallback (`uart0_putc_polled`) checking the Transmit FIFO Full flag (`UARTFR_TXFF`).
  - Interrupt-driven RX and TX backed by 64-byte ring buffers (`tx_rb` and `rx_rb`).
  - `UART0_IRQHandler` hooked to NVIC IRQ 5; manages FIFO thresholds via `UART0_IFLS` and interrupt masks/clears via `UART0_IMSC`, `UART0_MIS`, and `UART0_ICR`.
- **Formatted Kernel Printf (`lib/kprintf.h`, `lib/kprintf.c`)**:
  - Standalone, zero-allocation mini-`printf` (`kprintf`, `kvprintf`) with no standard libc dependencies.
  - Supports format specifiers: `%d` (signed decimal), `%u` (unsigned decimal), `%x`/`%X` (hexadecimal), `%s` (strings), `%c` (characters), and `%%`.
- **SysTick Timer Driver (`drivers/systick.h`, `drivers/systick.c`)**:
  - Configured ARM Cortex-M SysTick registers (`SYST_CSR`, `SYST_RVR`, `SYST_CVR`) for 1 kHz timebase (16,000 clock cycles per reload at 16 MHz).
  - Interrupt handler (`SysTick_Handler`) increments global atomic `g_tick_count`.
  - Millisecond query API: `systick_get_ticks()`.
- **Kernel Panic and Assertion Framework (`lib/assert.h`, `lib/assert.c`)**:
  - `panic(msg, file, line)` prints diagnostics over UART and permanently disables interrupts before halting with `wfi`.
  - `ASSERT(expr)` macro automatically captures file path, line number, and expression string.
- **Interrupt Vector Table (`boot/startup.c`)**:
  - Expanded vector table with all standard Cortex-M3 system exceptions and 64 external IRQs, binding `UART0_IRQHandler` to IRQ 5 and `SysTick_Handler` to exception 15.

**How We Achieved and Verified It:**
- Cleanly compiled bare-metal ELF using CMake + Ninja and `arm-none-eabi-gcc`.
- Booted `kernel.elf` under QEMU (`qemu-system-arm -machine lm3s6965evb -kernel build/kernel.elf -nographic`).
- Verified UART initialization and string transmission (`=== RTOS Kernel -- Milestone 1 ===`).
- Verified SysTick operation via a calibrated delay spin loop, measuring ticks elapsed (`Ticks elapsed during spin: 1`).
- Validated formatting engine across signed negative integers, unsigned integers, hex numbers, strings, and characters (`Formats: d=-42 u=42 x=abcd s=hello c=K`).
- Intentionally tripped an assertion (`ASSERT(1 == 2)`), verifying that `*** PANIC ***` reports file name, line number, and expression, then safely halts.

**Key Learning:** How interrupt-driven ring buffers decouple peripheral latency from application code, how power-of-2 bit masking enables efficient lock-free single-producer single-consumer buffers, how Cortex-M NVIC and SysTick timers operate at the register level, and how formatted printing can be implemented completely free of libc.

---

### Milestone 2 — Week 3: Tasks and the Context Switch ✅ (COMPLETED)
**Status:** Completed, verified, and running on QEMU.

**Acceptance:**
- Two tasks print alternating output under both cooperative and preemptive modes
- Registers survive a switch: test task fills R4–R11 with known pattern, yields, verifies them afterward

**What Was Built:**
- **Task Control Block (`kernel/task.h`, `kernel/task.c`)**:
  - `tcb_t` struct layout with `sp` as the first word (offset 0) for single-instruction assembly access.
  - Tracking fields: `state`, `priority`, `base_priority`, `delay`, `name`, `stack_base`, and `stack_size`.
  - Static task creation (`task_create`) preparing an 8-byte AAPCS-aligned stack frame.
  - Stack frame initialization:
    - Hardware auto-stacked frame: `xPSR = 0x01000000` (Thumb bit set), `PC = entry`, `LR = task_exit_error`, `R0 = arg`, and `R1-R3, R12` zeroed.
    - Software-saved frame: `R4-R11` initialized to 0.
- **Assembly PendSV Context Switch (`arch/cortex-m/context_switch.S`)**:
  - Hand-crafted ARM Thumb assembly handler bound to `PendSV_Handler` in the vector table.
  - Disables interrupts (`CPSID I`) during critical context save/restore.
  - Reads active `PSP` and pushes callee-saved registers (`STMDB R0!, {R4-R11}`).
  - Updates outgoing task's `tcb->sp` at offset 0.
  - Calls `sched_pick_next()` to select the next ready TCB.
  - Updates `g_current_task`, loads incoming task's `tcb->sp`, and pops callee-saved registers (`LDMIA R0!, {R4-R11}`).
  - Writes back updated `PSP`, re-enables interrupts (`CPSIE I`), and returns with `EXC_RETURN = 0xFFFFFFFD` (Thread mode on PSP).
- **Port and Startup Layer (`arch/cortex-m/port.h`, `arch/cortex-m/port.c`)**:
  - Configured exception priorities in `SHPR3 (0xE000ED20)`: `PendSV` at lowest priority (`0xFF`), `SysTick` just above (`0xE0`).
  - Implemented `port_yield()` triggering `PENDSVSET` in `ICSR (0xE000ED04)` accompanied by `dsb` and `isb` memory barriers.
  - Implemented `naked` `SVC_Handler` to launch the first task: loads first task's stack pointer into `PSP`, configures `CONTROL` register (bit 1 = PSP, Thread mode), sets `LR = 0xFFFFFFFD`, and returns to start execution.
- **Round-Robin Task Scheduler (`kernel/sched.h`, `kernel/sched.c`)**:
  - Implemented round-robin task picking across active ready tasks.
- **Register Survival Verification (`main.c`)**:
  - Dedicated test task (`task_reg_test`) loading unique sentinel values (`0x44444444`, `0x55555555`, `0x66666666`, `0x88888888`, etc.) into `R4-R11`.
  - Yields CPU, allowing other tasks to execute and touch registers, then reads back and verifies registers upon resumption.

**How We Achieved and Verified It:**
- Verified cooperative multi-tasking: `TaskA` and `TaskB` voluntarily calling `task_yield()` alternating indefinitely with clean UART output.
- Verified preemptive multi-tasking: `SysTick_Handler` issuing `port_yield()` to preempt running tasks asynchronously.
- Verified register preservation: `task_reg_test` continuously validated all callee-saved registers across switches, logging `REG TEST PASS: R4=0x44444444 R5=0x55555555 R6=0x66666666 R8=0x88888888` on every scheduling round with zero corruption.

**Key Learning:** Hardware exception frame auto-stacking (`R0-R3, R12, LR, PC, xPSR`) vs software stack preservation (`R4-R11`), separating kernel execution on `MSP` from user tasks on `PSP`, why `PendSV` must be at the lowest exception priority to prevent context switching inside higher-priority ISRs, and using `EXC_RETURN` values (`0xFFFFFFFD`) to control stack and privilege transition upon exception exit.

---

### Milestone 3 — Week 4: The Scheduler ✅ (COMPLETED)
**Status:** Completed, verified, and running on QEMU.

**Acceptance:**
- On QEMU: high-priority periodic tasks preempt low-priority busy loop and stay periodic
- Round-robin alternation verified within same-priority groups (High-A/High-B, Mid-A/Mid-B)
- Delay timing verified: High tasks wake every ~500 ticks, Mid tasks every ~200 ticks

**What Was Built:**
- **Priority Bitmap Scheduler (`kernel/sched.h`, `kernel/sched.c`)**:
  - 8 fixed priority levels (`NUM_PRIORITIES = 8`), lower number = higher priority.
  - Per-priority circular ready lists (`ready_lists[8]`) backed by a `ready_bitmap` for O(1) lookup of the highest-priority non-empty list via `__builtin_ctz` (count trailing zeros → least-significant set bit = highest priority).
  - `sched_pick_next()`: selects the head of the highest-priority ready list; performs round-robin rotation by moving the picked task to the tail of its priority list; manages task state transitions (`TASK_RUNNING ↔ TASK_READY`).
  - `sched_add_task()` / `sched_remove_task()`: insert/remove tasks from their priority's ready list and update the bitmap, all inside PRIMASK-based critical sections.
- **Time-Slice Preemption (`kernel/sched.c` — `sched_tick()`)**:
  - Called from `SysTick_Handler` every 1 ms tick.
  - Decrements the running task's `time_slice` counter; on expiry, reloads the slice and triggers `port_yield()` (PENDSVSET) to invoke PendSV for context switch.
  - Only accounts ticks for tasks in `TASK_RUNNING` state, preventing stale accounting on delayed/blocked tasks.
- **Delay List and Task Sleep (`kernel/sched.c`, `kernel/task.c`)**:
  - `task_delay(ticks)`: moves the calling task from its ready list to an unsorted delay list, records `wake_tick` (wraparound-safe unsigned addition), then triggers PendSV.
  - `sched_tick()` scans the delay list each tick, waking tasks whose `wake_tick` has been reached (wraparound-safe signed comparison via `tick_reached()`).
  - `sched_delay_task()` / `sched_wake_task()`: encapsulate delay-list ↔ ready-list transitions with bitmap updates, all under critical sections.
- **Idle Task (`kernel/sched.c`)**:
  - Created at priority 7 (lowest) during `sched_init()`, always on the ready list.
  - Guarantees `ready_bitmap` is never zero (safe for `__builtin_ctz`) and executes `WFI` in a loop.
- **Critical Sections (`arch/cortex-m/port.h`)**:
  - `port_enter_critical()` / `port_exit_critical()`: save/restore `PRIMASK` to support correct nesting.
  - Every kernel function that modifies shared state (`ready_lists`, `ready_bitmap`, `delay_list`) is wrapped in a critical section.
  - Documented: `sched_add_task`, `sched_remove_task`, `sched_tick`, `sched_delay_task`, `sched_wake_task` all use critical sections.

**How We Achieved and Verified It:**
- Built a 5-task demo in `main.c`: two high-priority (prio=1, 500ms delay), two mid-priority (prio=3, 200ms delay), one low-priority busy-loop (prio=5).
- Booted under QEMU and observed correct scheduling behavior:
  - **Priority preemption**: High-A/B always run immediately upon waking, preempting the Low busy-loop.
  - **Round-robin**: High-A and High-B alternate at the same priority; Mid-A and Mid-B alternate at the same priority.
  - **Delay accuracy**: High tasks print every ~500 ticks, Mid tasks every ~200 ticks, matching `task_delay()` values.
  - **Low task fills gaps**: runs its busy-loop only when no higher-priority task is ready.
  - **Idle task**: never scheduled because Low never sleeps — correct behavior.

**Bugs Found and Fixed During Development:**
1. **`find_highest_priority()` using `__builtin_clz` instead of `__builtin_ctz`** (critical bug):
   - `__builtin_clz` (count leading zeros) finds the most-significant set bit — the *lowest* scheduling priority (highest number). With `ready_bitmap = 0xAA` (priorities 1,3,5,7), it returned priority 0, which had no tasks. `list_head` on the empty list returned the sentinel node, `CONTAINER_OF` computed a garbage `tcb_t*`, PendSV loaded a bogus stack pointer, and the CPU hit a silent HardFault (spinning forever in `Default_Handler`).
   - **Fix**: replaced with `__builtin_ctz` (count trailing zeros), which finds the least-significant set bit — the *highest* scheduling priority (lowest number). On ARM Cortex-M3 this compiles to `RBIT` + `CLZ`.
2. **`sched_pick_next()` not managing task state transitions** (correctness bug):
   - The outgoing task was never transitioned from `TASK_RUNNING` to `TASK_READY`, and the incoming task was never marked `TASK_RUNNING`. This caused `sched_tick()`'s guard (`state == TASK_RUNNING`) to always fail after the first context switch, silently disabling time-slice preemption.
   - **Fix**: added state transitions in `sched_pick_next()` — outgoing task set to `TASK_READY` (skipped if already `TASK_DELAYED`), incoming task set to `TASK_RUNNING`.

**Key Learning:** Why `CLZ` and `CTZ` are fundamentally different operations for priority bitmaps (CLZ finds *lowest* priority, CTZ finds *highest* priority when lower number = higher priority), why task state must be managed as a contract between the scheduler and the tick handler, and how a Cortex-M silent HardFault (via `Default_Handler` spin loop) can masquerade as a scheduler hang.

---

### Milestone 4 — Week 5: Synchronization Primitives & Priority Inheritance ✅ (COMPLETED)
**Status:** Completed, verified on QEMU and via host unit tests.

**Acceptance:**
- Priority-inversion demo: L holds mutex, H waits, M is CPU-bound
  - Without inheritance: H starves
  - With inheritance: L is boosted, H finishes promptly
  - Log timestamps to prove it
- Producer/consumer bounded queue stress test: fixed message count, zero loss or duplication

**What Was Built:**
- **Unified Error Codes & ISR Guard (`kernel/rtos_err.h`, `arch/cortex-m/port.h`)**:
  - Defined `RTOS_OK`, `RTOS_ERR_TIMEOUT`, `RTOS_ERR_INVALID`, `RTOS_ERR_ISR`, `RTOS_ERR_NOT_OWNER`, `RTOS_ERR_DEADLOCK`, `RTOS_ERR_FULL`, `RTOS_ERR_EMPTY`, plus `RTOS_NO_WAIT` and `RTOS_WAIT_FOREVER`.
  - Added `port_in_isr()` reading `IPSR[8:0]` inside `arch/cortex-m/port.h` so `kernel/` stays hardware-agnostic while forbidding blocking calls from Handler mode.
- **Dual-Node Blocking & Priority Updates (`kernel/task.h`, `kernel/task.c`, `kernel/sched.h`, `kernel/sched.c`)**:
  - Added `wait_node`, `wait_list`, `waiting_mutex`, `held_mutexes`, `wait_data`, `wait_status`, and `wait_timeout_cb` to `tcb_t` (keeping `sp` at offset 0).
  - Implemented `sched_wait_list_insert()` (priority-ordered, FIFO among equal priorities), `sched_block_current()` (simultaneously links `wait_node` into primitive wait list and `ready_node` into `delay_list` for timed waits), `sched_unblock_task()`, and `sched_set_priority()` (moves ready/running tasks between `ready_lists[]` and re-sorts blocked tasks inside their `wait_list`).
  - Updated `sched_tick()` to cancel expired `TASK_BLOCKED` waits, remove `wait_node`, set `RTOS_ERR_TIMEOUT`, and invoke `wait_timeout_cb` (for mutex un-boosting on waiter timeout).
- **Counting Semaphore (`kernel/sem.h`, `kernel/sem.c`)**:
  - `sem_init()`, `sem_take()`, `sem_give()`, `sem_take_from_isr()`, `sem_give_from_isr()`.
  - Priority-ordered wait list, tick-wraparound-safe timeouts, and direct handoff on `sem_give()` to prevent stolen wakeups.
- **Mutex with Transitive Priority Inheritance (`kernel/mutex.h`, `kernel/mutex.c`)**:
  - `mutex_init()`, `mutex_init_ex()` (toggle PI on/off for comparison demo), `mutex_lock()`, `mutex_unlock()`.
  - Strict ownership enforcement (`RTOS_ERR_NOT_OWNER`), non-recursive deadlock detection (`RTOS_ERR_DEADLOCK`), direct ownership handoff, and `held_mutexes` list for accurate priority recalculation.
  - Full transitive priority propagation across `A → B → C` wait chains (`waiting_mutex → owner`), plus un-boost cleanup on waiter timeout.
- **Fixed-Size Static Message Queue (`kernel/queue.h`, `kernel/queue.c`)**:
  - `queue_init()`, `queue_send()`, `queue_recv()`, `queue_send_from_isr()`, `queue_recv_from_isr()`, `queue_count()`.
  - Caller-owned static storage, byte-copy semantics (no `libc` `memcpy` dependency), separate `send_wait_list`/`recv_wait_list`, and direct waiter handoff via `wait_data`.
- **Host Unit Test Suite (`tests/host/`)**:
  - Built CMake host test suite with stubs for `port.h`, `systick.h`, `kprintf.h`, and `assert.h` covering scheduler round-robin, tick wraparound, semaphore priority wakeup/timeout, mutex ownership/deadlock, transitive `A → B → C` inheritance, multi-hold + waiter timeout un-boost, queue wraparound/handoff, ISR guards, and invalid-argument checks.

**How We Achieved and Verified It:**
- Ran a 5-phase demo under QEMU (`lm3s6965evb`):
  1. Priority inversion **without** PI (`inherit_prio=0`): `M` preempted `L` and starved `H`.
  2. Priority inversion **with** PI (`inherit_prio=1`): `L` boosted to `H`'s priority, blocking `M` so `H` finished promptly.
  3. Transitive PI (`A → B → C` chain with `SpoilerS`): priority propagated `1 → 3 → 5` so `C` and `A` finished before `SpoilerS`.
  4. Timeout & negative return-code checks: `sem_take` timeout returned `RTOS_ERR_TIMEOUT`, non-owner `mutex_unlock` returned `RTOS_ERR_NOT_OWNER`.
  5. Bounded producer/consumer queue stress test (200 messages, 8-slot capacity): `lost=0`, `dup=0`, `bad_csum=0`.
- Verified all portable kernel unit tests pass in `build_host` with balanced critical-section depth checks.

**Key Learning:** Why timed waits require two intrusive list nodes (`ready_node` and `wait_node`), how direct handoff prevents stolen wakeups, why mutexes require strict ownership and cannot be used from ISRs, and how transitive priority inheritance differs from Priority Ceiling Protocol.

---

### Milestone 5 — Week 6: Robustness and Fault Handling ✅ (COMPLETED)
**Status:** Completed and verified on QEMU (`lm3s6965evb`).

**Acceptance:**
- Each fault produces correct human-readable decoded output
- Printed PC + `addr2line` lands on the offending source line

**What Was Built:**
- **Polled `kprintf_polled()` & Zero-Padded Hex (`lib/kprintf.h`, `lib/kprintf.c`, `lib/assert.c`)**:
  - Refactored `kprintf.c` around a shared `kvprintf()` helper exposing both interrupt-driven `kprintf()` and polled `kprintf_polled()` (using `uart0_putc_polled()` so crash dumps never drop bytes past the 64-byte TX ring buffer when interrupts are masked).
  - Added `'0'`-padding + width support (`%08x` / `%08X`) for readable 32-bit register/address dumps.
  - Updated `panic()` in `lib/assert.c` to disable interrupts (`cpsid i`) and halt with `wfi`.
- **Stack Painting, Canaries & High-Water Mark (`kernel/task.h`, `kernel/task.c`, `kernel/sched.c`)**:
  - `task_create()` paints the full stack with `STACK_PAINT_WORD` (`0xA5A5A5A5u`) and writes `STACK_CANARY_WORDS = 2` guard words of `STACK_CANARY_MAGIC` (`0xDEADC0DEu`) at `stack_base[0..1]`.
  - `task_check_stack_canary()` verifies both canary integrity and `sp >= stack_base + STACK_CANARY_WORDS`, printing task name/SP/base/canary values via `kprintf_polled()` and calling `panic()` on overflow.
  - Called `task_check_stack_canary(g_current_task)` at the top of `sched_pick_next()` so every context switch checks the outgoing task.
  - Implemented `task_stack_high_water_mark()` returning peak stack usage in bytes.
- **Assembly Fault Trampolines (`arch/cortex-m/fault_asm.S`)**:
  - Implemented strong `HardFault_Handler`, `MemManage_Handler`, `BusFault_Handler`, and `UsageFault_Handler` overriding the weak aliases in `boot/startup.c` (with `.type ..., %function` for Thumb vector bits).
  - Shared `fault_common` tests bit 2 of `EXC_RETURN` (`TST LR, #4`) to load `MSP` or `PSP` into `R0`, passes `EXC_RETURN` in `R1` and `fault_type` (`0..3`) in `R2`, and tail-calls `fault_handler()`.
- **Fault Configuration, MPU Guards & C Decoder (`arch/cortex-m/fault.h`, `arch/cortex-m/fault.c`)**:
  - `fault_init()` enables `MEMFAULTENA`, `BUSFAULTENA`, `USGFAULTENA` in `SCB_SHCSR (0xE000ED24)` and `UNALIGN_TRP` + `DIV_0_TRP` in `SCB_CCR (0xE000ED14)`.
  - `fault_enable_mpu_guards()` enables 2 minimal MPU guard regions with `PRIVDEFENA=1`: Region 0 (`0x00000000`, 32 B, No Access, `XN`) to catch null-pointer dereferences, and Region 1 (`0x20000000`, 64 KB SRAM, RW, `XN=1`) to catch execute-from-SRAM-data.
  - `fault_handler()` prints task name, active stack (`PSP`/`MSP`), `EXC_RETURN`, stacked `R0–R3, R12, LR, PC, xPSR`, raw and decoded `CFSR (0xE000ED28)`, `HFSR (0xE000ED2C)`, `MMFAR (0xE000ED34)` (if `MMARVALID`), `BFAR (0xE000ED38)` (if `BFARVALID`), and an `arm-none-eabi-addr2line` hint, then halts cleanly.
- **Interactive Fault Test Menu (`main.c`, `CMakeLists.txt`)**:
  - Added `fault_asm.S` and `fault.c` to `CMakeLists.txt`.
  - Built an interactive UART menu (`[0-7]`) with optional compile-time `FAULT_TEST_SELECT` override covering high-water-mark report plus all 7 fault scenarios.

**How We Achieved and Verified It:**
- Verified every deliberate fault test in QEMU (`lm3s6965evb`):
  - **[1] Null dereference:** `MemManage`, `CFSR = 0x00000082` (`DACCVIOL` + `MMARVALID`), `MMFAR = 0x00000000`.
  - **[2] Divide by zero:** `UsageFault`, `CFSR = 0x02000000` (`DIVBYZERO`), `R2 = 0x2A`, `R3 = 0`.
  - **[3] Unaligned access:** `UsageFault`, `CFSR = 0x01000000` (`UNALIGNED`), `R3 = 0x20000001`.
  - **[4] Execute from data:** `MemManage`, `CFSR = 0x00000001` (`IACCVIOL`), `PC = 0x20000008`, `LR = 0x000017F1`.
  - **[5] Stack overflow:** `Victim` overflowed its 512-byte stack (`sp = 0x20000830 < base = 0x20000850`), overwriting `canary[0]` (`0xDEADC0DE → 0x00000007`), caught on context switch and halted via `panic()`.
  - **[6] Bad function pointer:** `UsageFault`, `CFSR = 0x00020000` (`INVSTATE`), `PC = 0x00001848`, `xPSR = 0x00000000`, `LR = 0x00001865`.
  - **[7] HardFault escalation:** disabled `USGFAULTENA`, triggered divide-by-zero → `HardFault`, `HFSR = 0x40000000` (`FORCED`), `CFSR = 0x02000000` (`DIVBYZERO`).

**Bugs Found and Fixed During Development:**
1. **`drivers/uart.c` interrupt register offsets shifted by `+0x004`:** `IFLS`, `IMSC`, `MIS`, and `ICR` were defined at `0x038/0x03C/0x044/0x048` instead of `0x034/0x038/0x040/0x044`, preventing UART0 RX interrupts from ever firing (`uart0_getc()` received nothing in the interactive menu). Fixed to the correct PL011/LM3S6965 offsets.
2. **Test 6 (`bad_addr = 0x20000000`) hit MPU `XN` before `INVSTATE`:** Because MPU Region 1 marked SRAM `XN=1`, calling `0x20000000` raised `MemManage (IACCVIOL)` on fetch even though `xPSR.T` cleared to `0`. Changed `bad_addr` to an even address in executable Flash (`(uintptr_t)fault_test_bad_fn_ptr & ~1u`), cleanly triggering `UsageFault (INVSTATE)`.

**Key Learning:** Why fault handlers and `panic()` must use polled UART TX instead of interrupt-driven ring buffers, how `EXC_RETURN` bit 2 separates `MSP` vs `PSP` frames in assembly, how `SHCSR` controls escalation into `HardFault`, why `0x00000000` (Flash) and `0x20000000` (SRAM) need MPU guards on Cortex-M3 to catch null-dereference and execute-from-data, and how MPU `XN` checks interact with `INVSTATE` on instruction fetch.

---

### Milestone 6 — Week 7: ARINC 653-Style Partitioning
**Build:**
- Static config table: partition id, memory regions (code/data/stack), time window length, member tasks
- Major frame scheduler: fixed partition order, each runs only in its window; within a partition the priority scheduler runs as before; window boundaries driven by tick
- MPU (PMSAv7) reprogrammed on every partition switch: partition accesses only its own memory + permitted peripherals; background region denies everything else
- Health monitor: MemManage fault in partition → record fault, mark partition faulted, apply recovery action (restart or idle), other partitions keep schedule
- Inter-partition communication: kernel-owned sampling ports and queuing ports only (copy through kernel)

**Acceptance:**
- Partition A writes to Partition B's memory → faults, report names A, B's timing/data unaffected
- Partition A spins forever → cut off at window boundary, B and C stay on schedule; timing logs over many major frames prove temporal isolation

**Learn:** Why avionics wants spatial/temporal partitioning; what a major frame is; why config is static; how this compares to a general-purpose OS.

---

### Milestone 7 — Week 8: Requirements, Coverage, CI, Documentation
**Build:**
- `requirements.md`: 40–60 numbered requirements (e.g. `SCHED-REQ-004: The kernel shall select the highest-priority ready task in constant time`)
- `traceability.md`: each requirement → code that implements it → tests that verify it. CI script fails if any requirement has no test.
- Host-side coverage (gcov): ≥90% branch coverage on scheduler, queue, mutex logic. MC/DC-style test cases documented for scheduler key decisions.
- QEMU-based CI: boot image → run all demos → compare UART log against expected
- Final docs: architecture diagram, memory map, context switch sequence diagram, partition timeline diagram, known limitations
- Benchmarks: emulated instruction counts for context switch, semaphore give/take, queue send/receive (clearly labelled as emulated)

**Acceptance:**
- Fresh clone builds and passes CI
- README lets a stranger reproduce demos in under 10 minutes

---

## 7. Key Design Decisions (write a short decision record for each)

1. Static vs dynamic task creation → **recommended: static allocation** of TCBs and stacks
2. Time slice length and tick rate
3. Priority ordering convention (lower number = higher priority, or reverse — be consistent)
4. Where critical sections are needed and why disabling interrupts is acceptable there
5. Priority inheritance limits (no priority ceiling in this version — document why)
6. How partition switching interacts with the tick and in-flight context switches

---

## 8. Testing Strategy

| Layer | Method |
|-------|--------|
| Pure logic | Host unit tests: lists, ring buffer, queue state machine, scheduler decisions, timer wraparound, mutex inheritance chains |
| Integration | QEMU tests: scripted scenarios with expected UART logs |
| Error paths | Negative tests: every error return code exercised at least once |
| Fault injection | Milestone 5 fault tests as automated QEMU cases |
| Static analysis | CI with zero warnings |
| Stress/soak | Preemptive demo for extended ticks: check canaries intact, no starvation, queue counts consistent |

---

## 9. Common Pitfalls

| Pitfall | Why It Matters |
|---------|---------------|
| Thumb bit not set in initial xPSR (`0x01000000`) | Immediate fault on first task switch |
| Wrong `EXC_RETURN` value | CPU returns to wrong mode or stack |
| Stack not 8-byte aligned (AAPCS) | Subtle bugs with printf and 64-bit arithmetic |
| SysTick and PendSV same priority, or PendSV not lowest | Context switches happen inside other ISRs |
| Memory barrier (`dsb`/`isb`) in wrong place | Required after writing VTOR, CONTROL, MPU registers |
| Linker script placing `.data` initializers wrongly | Corrupted globals only visible after a reset |
| Reading QEMU timing as real timing | Use tick counts, not wall-clock, for correctness |
| Over-long critical sections | Produces jitter that looks like a scheduler bug |

---

## 10. Interview Talking Points

- Walk through power-on → first task running: every register and memory region involved
- What hardware pushes on exception entry vs. what PendSV pushes, and why
- Priority inversion demo + why inheritance ≠ ceiling protocol
- How to decode a HardFault from stacked PC and CFSR
- Spatial vs temporal partitioning + how MPU switch and major frame enforce each
- What your tests do and do not prove, and what MC/DC adds over branch coverage

---

## 11. Resume Bullets (fill in measured numbers)

- Built a preemptive RTOS kernel from scratch in C and ARM assembly for Cortex-M under QEMU: PendSV context switch, O(1) priority scheduler, semaphores, queues and priority-inheritance mutexes, with HardFault decoding and stack-overflow detection.
- Implemented ARINC 653-style spatial and temporal partitioning using the MPU and a static major-frame schedule, with a health monitor that contains faults per partition.
- Established requirement-traced verification: [N] requirements mapped to [M] tests, [X]% branch coverage on kernel logic, CI that boots the image in QEMU and checks output.

---

## 12. Definition of Done

- [x] Boots from reset vector with hand-written startup and linker script
- [x] Preemptive scheduler, semaphore, mutex with inheritance, queue — all demonstrated
- [x] Fault tests produce correct decoded reports
- [ ] Partitioning demo shows both spatial and temporal isolation
- [ ] Requirements, traceability and coverage reports committed or generated in CI
- [ ] README with architecture diagram, build/run steps, demo logs, and an honest limitations section
- [ ] Can explain every line of the context switch without looking at it

---

## 13. References

- ARM Architecture Reference Manual, ARMv7-M profile (exception model, PMSAv7, SCB)
- ARM Cortex-M3 or Cortex-M4 Generic User Guide (register descriptions)
- Joseph Yiu — *The Definitive Guide to ARM Cortex-M3 and Cortex-M4 Processors*
- Procedure Call Standard for the Arm Architecture (AAPCS)
- FreeRTOS Cortex-M port (`port.c`, `portasm.s`, `tasks.c`) — read **after** finishing your own, for comparison only
- ARINC 653 overview material and introduction to DO-178C and structural coverage criteria
- QEMU documentation for the ARM system emulator and chosen machine model

---

## 14. What Sets This Repository Apart

Existing public projects show cooperative or basic preemptive kernels on QEMU. None combine:
- ARINC 653-style MPU partitioning
- Requirement traceability
- Measured structural coverage

**on a QEMU target.** That combination is the differentiator.

**Rules for using other people's code:** Design and build yours first → read theirs to compare → check each license → never paste code you don't understand → credit inspirations in your README.
