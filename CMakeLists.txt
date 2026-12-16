cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/aarch64-toolchain.cmake
        CACHE FILEPATH "Cross toolchain file")
endif()

project(mini_os LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_program(QEMU_SYSTEM_AARCH64 qemu-system-aarch64 REQUIRED)
find_program(GDB_MULTIARCH gdb-multiarch
    HINTS $ENV{HOME}/.local/bin /usr/bin
    REQUIRED)

set(LINKER_SCRIPT ${CMAKE_CURRENT_SOURCE_DIR}/linker.ld)

add_executable(kernel.elf
    src/boot.S
    src/vectors.S
    src/context.S
    src/kernel.c
    src/kprintf.c
    src/uart.c
    src/gic.c
    src/timer.c
    src/trap.c
    src/pmm.c
    src/thread.c
)

target_include_directories(kernel.elf PRIVATE src)

target_compile_options(kernel.elf PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-ffreestanding -fno-builtin -fno-stack-protector
        -fno-pie -mgeneral-regs-only -Wall -Wextra -Werror -O2 -g>
    $<$<COMPILE_LANGUAGE:ASM>:-g>
)

target_link_options(kernel.elf PRIVATE
    -nostdlib
    -nostartfiles
    -no-pie
    -Wl,-T,${LINKER_SCRIPT}
    -Wl,--build-id=none
    -Wl,--gc-sections
    -Wl,-Map,${CMAKE_BINARY_DIR}/kernel.map
)

set_target_properties(kernel.elf PROPERTIES
    LINK_DEPENDS ${LINKER_SCRIPT}
)

# 额外生成原始的 flat binary，便于后续引导方式使用
add_custom_command(TARGET kernel.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary
        $<TARGET_FILE:kernel.elf>
        ${CMAKE_BINARY_DIR}/kernel.bin
    COMMENT "Generating kernel.bin"
)

set(QEMU_COMMON
    -machine virt,gic-version=2
    -cpu cortex-a72
    -m 128M
    -kernel $<TARGET_FILE:kernel.elf>)

# cmake --build build --target run
add_custom_target(run
    COMMAND ${QEMU_SYSTEM_AARCH64} ${QEMU_COMMON} -nographic
    DEPENDS kernel.elf
    USES_TERMINAL
    COMMENT "Running mini-os in QEMU (Ctrl-A X to quit)"
)

# cmake --build build --target qemu-gdb
# 启动并停在复位入口，等待 GDB 连接 localhost:1234
add_custom_target(qemu-gdb
    COMMAND ${QEMU_SYSTEM_AARCH64} ${QEMU_COMMON} -nographic -s -S
    DEPENDS kernel.elf
    USES_TERMINAL
    COMMENT "Waiting for GDB on localhost:1234"
)

# cmake --build build --target debug
# 自动启动 QEMU（-s -S），再用 gdb-multiarch 连接并停在 kmain
add_custom_target(debug
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/debug.sh
        $<TARGET_FILE:kernel.elf>
        ${QEMU_SYSTEM_AARCH64}
        ${GDB_MULTIARCH}
    DEPENDS kernel.elf
    USES_TERMINAL
    COMMENT "Debugging mini-os with QEMU + gdb-multiarch"
)
