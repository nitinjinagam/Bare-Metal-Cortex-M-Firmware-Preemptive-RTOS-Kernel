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

### Milestone 3 — Week 4: The Scheduler
**Build:**
- Fixed priority levels (e.g. 8). Per-priority ready lists + non-empty bitmap → O(1) `pick_next` via CLZ
- Round-robin among equal-priority tasks per tick (configurable time slice)
- `task_delay(ticks)` with sleep list ordered by wake time + tick-wraparound-safe comparison
- Idle task at lowest priority
- Critical sections via PRIMASK save/restore — document every kernel path that uses them; keep them short

**Acceptance:**
- Host unit tests: scheduler picks correct task for scripted ready/block/unblock sequences, including tick counter wraparound
- On QEMU: high-priority periodic task preempts low-priority busy loop and stays periodic

---

### Milestone 4 — Week 5: Synchronization Primitives & Priority Inheritance
**Build:**
- Counting semaphore with priority-ordered wait list and timeouts
- Mutex with ownership checking and **transitive** priority inheritance (A→B→C chain)
- Fixed-size message queue: static storage, copy semantics, blocking send/receive with timeouts
- Rule: no blocking calls from interrupt context — provide `_from_isr` variants

**Acceptance:**
- Priority-inversion demo: L holds mutex, H waits, M is CPU-bound
  - Without inheritance: H starves
  - With inheritance: L is boosted, H finishes promptly
  - Log timestamps to prove it
- Producer/consumer bounded queue stress test: fixed message count, zero loss or duplication

---

### Milestone 5 — Week 6: Robustness and Fault Handling
**Build:**
- Stack canary check at every context switch + high-water-mark API
- HardFault handler in assembly:
  - Test bit 2 of LR to determine which stack was in use
  - Pass stacked frame to C function that prints R0–R3, R12, LR, PC, xPSR
  - Decode `CFSR (0xE000ED28)`, `HFSR (0xE000ED2C)`, `MMFAR (0xE000ED34)`, `BFAR (0xE000ED38)`
- Enable UsageFault, BusFault, MemManage handlers separately
- Enable divide-by-zero and unaligned-access traps via CCR
- Deliberate fault tests: null dereference, divide by zero, unaligned access, execute from data, stack overflow, bad function pointer

**Acceptance:**
- Each fault produces correct human-readable decoded output
- Printed PC + `addr2line` lands on the offending source line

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
- [ ] Preemptive scheduler, semaphore, mutex with inheritance, queue — all demonstrated
- [ ] Fault tests produce correct decoded reports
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
