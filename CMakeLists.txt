cmake_minimum_required(VERSION 3.20)
project(qemu_rtos C ASM)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CPU_FLAGS
    -mcpu=cortex-m3
    -mthumb
    -mfloat-abi=soft
)

add_compile_options(
    ${CPU_FLAGS}
    -Wall
    -Wextra
    -Werror
    -O0
    -g3
    -ffreestanding
    -fno-builtin
    -fdata-sections
    -ffunction-sections
)

add_link_options(
    ${CPU_FLAGS}
    -T${CMAKE_CURRENT_SOURCE_DIR}/boot/linker.ld
    -nostdlib
    -Wl,--gc-sections
    -Wl,-Map=${CMAKE_BINARY_DIR}/kernel.map
)

set(SOURCES
    arch/cortex-m/context_switch.S
    arch/cortex-m/fault_asm.S
    arch/cortex-m/port.c
    arch/cortex-m/fault.c
    boot/startup.c
    drivers/systick.c
    drivers/uart.c
    lib/ringbuf.c
    lib/kprintf.c
    lib/assert.c
    kernel/sched.c
    kernel/task.c
    kernel/queue.c
    kernel/mutex.c
    kernel/sem.c
    main.c
)

add_executable(kernel.elf ${SOURCES})

set(DIRS
    arch/cortex-m
    drivers
    lib
    boot
    kernel
)

target_include_directories(kernel.elf PRIVATE ${DIRS})

# Target to generate binary and print size
add_custom_command(TARGET kernel.elf POST_BUILD
    COMMAND ${CMAKE_SIZE} kernel.elf
    COMMAND ${CMAKE_OBJCOPY} -O binary kernel.elf kernel.bin
    COMMENT "Building binary and printing size"
)
