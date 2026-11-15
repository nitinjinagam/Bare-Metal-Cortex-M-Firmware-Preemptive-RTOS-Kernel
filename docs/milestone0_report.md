# Milestone 0 Verification Report

**Date:** November 15, 2026  
**Target:** ARM Cortex-M3 (`-machine lm3s6965evb`)  
**Status:** PASS  

---

## 1. Deliverables Completed

- [x] **Repository layout**: Established `boot/`, `arch/`, `kernel/`, `drivers/`, `lib/`, `tests/`, `docs/`, `cmake/`.
- [x] **Linker script (`boot/linker.ld`)**:
  - Memory mapped to LM3S6965: Flash 256KB (`0x00000000`), RAM 64KB (`0x20000000`).
  - Symbols exported: `_stext`, `_etext`, `_sdata`, `_edata`, `_sidata`, `_sbss`, `_ebss`, `_estack`.
  - Reserved 16KB static task stack section (`.task_stacks`).
  - MSP stack check (`_min_stack_size = 2KB`).
- [x] **Vector table & Startup (`boot/startup.c`)**:
  - Vector table in `.isr_vector` with initial MSP (`0x20010000`) and Thumb reset vector.
  - Core exception vectors defined with weak fallback to `Default_Handler`.
  - `Reset_Handler` initializes C runtime: copies `.data` LMA -> VMA and zeroes `.bss`, then calls `main()`.
- [x] **CMake & Toolchain setup**:
  - `cmake/arm-none-eabi.cmake` configured.
  - `-Wall -Wextra -Werror -O0 -g3 -ffreestanding -mcpu=cortex-m3 -mthumb`.
- [x] **Automated Acceptance Test (`tests/qemu/test_milestone0.py`)**:
  - Boots in QEMU with GDB connected via `:1234`.

---

## 2. Acceptance Criteria Results

| Check | Expected | Actual | Result |
|---|---|---|---|
| Reset vector entry | GDB halts at `Reset_Handler` | `$pc = 0x4e <Reset_Handler+6>` | **PASS** |
| Initial stack pointer | Top of 64KB RAM (`0x20010000`) | `$sp = 0x2000fff0` (entry frame) | **PASS** |
| `.data` initialization | `g_test_data == 0xDEADBEEF` at `main` entry | `$1 = 0xdeadbeef` | **PASS** |
| `.bss` zero initialization | `g_test_bss == 0x0` at `main` entry | `$2 = 0x0` | **PASS** |
| Runtime variable update | `g_test_data == 0xDEADBEF0`, `g_test_bss == 0xCAFEBABE` | `$3 = 0xdeadbef0`, `$4 = 0xcafebabe` | **PASS** |
| **MPU Check (`0xE000ED90`)** | `MPU_TYPE != 0` (Week 1 requirement) | `0x00000800` (8 MPU regions) | **PASS** |

### Conclusion on Machine Selection
The MPU test confirmed `MPU_TYPE = 0x800` (8 regions). We can safely continue with `-machine lm3s6965evb` for all milestones, including ARINC 653 MPU partitioning (Milestone 6).
