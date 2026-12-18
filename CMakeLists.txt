cmake_minimum_required(VERSION 3.20)

set(ARCH "aarch64" CACHE STRING "Target architecture (arch/<ARCH>)")
set(BOARD "qemu_virt" CACHE STRING "Target board (bsp/<BOARD>)")
option(MINI_OS_MMU_EXPERIMENT "Enable Stage 11 AArch64 identity-map experiment" OFF)

set(ARCH_DIR ${CMAKE_CURRENT_SOURCE_DIR}/arch/${ARCH})
set(BOARD_DIR ${CMAKE_CURRENT_SOURCE_DIR}/bsp/${BOARD})
set(ARCH_TOOLCHAIN_FILE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/${ARCH}-toolchain.cmake)

if(NOT EXISTS ${ARCH_DIR}/arch.cmake)
    message(FATAL_ERROR "Unknown ARCH='${ARCH}': missing ${ARCH_DIR}/arch.cmake")
endif()
if(NOT EXISTS ${BOARD_DIR}/board.cmake)
    message(FATAL_ERROR "Unknown BOARD='${BOARD}': missing ${BOARD_DIR}/board.cmake")
endif()
if(NOT EXISTS ${ARCH_TOOLCHAIN_FILE})
    message(FATAL_ERROR "Missing toolchain file: ${ARCH_TOOLCHAIN_FILE}")
endif()

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE
        ${ARCH_TOOLCHAIN_FILE}
        CACHE FILEPATH "Cross toolchain file")
endif()

project(mini_os LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(${ARCH_DIR}/arch.cmake)
include(${BOARD_DIR}/board.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/kernel/kernel.cmake)

find_program(QEMU_SYSTEM ${ARCH_QEMU_PROGRAM} REQUIRED)
find_program(GDB_PROGRAM ${ARCH_GDB_PROGRAM}
    HINTS $ENV{HOME}/.local/bin /usr/bin
    REQUIRED)

message(STATUS "mini-os: ARCH=${ARCH}, BOARD=${BOARD}")
message(STATUS "mini-os: MMU experiment=${MINI_OS_MMU_EXPERIMENT}")
message(STATUS "mini-os: QEMU SMP CPUs=${BOARD_QEMU_SMP}")
message(STATUS "mini-os: linker script=${BOARD_LINKER_SCRIPT}")

add_executable(kernel.elf
    ${ARCH_SOURCES}
    ${BOARD_SOURCES}
    ${KERNEL_SOURCES}
)

target_include_directories(kernel.elf PRIVATE
    ${ARCH_INCLUDE_DIRS}
    ${BOARD_INCLUDE_DIRS}
    ${KERNEL_INCLUDE_DIRS}
)

target_compile_definitions(kernel.elf PRIVATE
    MINI_OS_MMU_EXPERIMENT=$<BOOL:${MINI_OS_MMU_EXPERIMENT}>
)

target_compile_options(kernel.elf PRIVATE
    $<$<COMPILE_LANGUAGE:C>:-ffreestanding -fno-builtin -fno-stack-protector
        -fno-pie -Wall -Wextra -Werror -O2 -g ${ARCH_C_FLAGS}>
    $<$<COMPILE_LANGUAGE:ASM>:-g ${ARCH_ASM_FLAGS}>
)

target_link_options(kernel.elf PRIVATE
    -nostdlib
    -nostartfiles
    -no-pie
    -Wl,-T,${BOARD_LINKER_SCRIPT}
    -Wl,--build-id=none
    -Wl,--gc-sections
    -Wl,-Map,${CMAKE_BINARY_DIR}/kernel.map
)

set_target_properties(kernel.elf PROPERTIES
    LINK_DEPENDS ${BOARD_LINKER_SCRIPT}
)

# 额外生成原始的 flat binary，便于后续引导方式使用
add_custom_command(TARGET kernel.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary
        $<TARGET_FILE:kernel.elf>
        ${CMAKE_BINARY_DIR}/kernel.bin
    COMMENT "Generating kernel.bin"
)

set(QEMU_COMMON
    -machine ${BOARD_QEMU_MACHINE}
    -cpu ${BOARD_QEMU_CPU}
    -m ${BOARD_QEMU_MEMORY}
    -smp ${BOARD_QEMU_SMP}
    -kernel $<TARGET_FILE:kernel.elf>)

# cmake --build build --target run
add_custom_target(run
    COMMAND ${QEMU_SYSTEM} ${QEMU_COMMON} -nographic
    DEPENDS kernel.elf
    USES_TERMINAL
    COMMENT "Running mini-os in QEMU (Ctrl-A X to quit)"
)

# cmake --build build --target qemu-gdb
# 启动并停在复位入口，等待 GDB 连接 localhost:1234
add_custom_target(qemu-gdb
    COMMAND ${QEMU_SYSTEM} ${QEMU_COMMON} -nographic -s -S
    DEPENDS kernel.elf
    USES_TERMINAL
    COMMENT "Waiting for GDB on localhost:1234"
)

# cmake --build build --target debug
# 自动启动 QEMU（-s -S），再用 gdb-multiarch 连接并停在 kmain
add_custom_target(debug
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/debug.sh
        $<TARGET_FILE:kernel.elf>
        ${QEMU_SYSTEM}
        ${GDB_PROGRAM}
        "${BOARD_QEMU_MACHINE}"
        ${BOARD_QEMU_CPU}
        ${BOARD_QEMU_MEMORY}
        ${BOARD_QEMU_SMP}
        ${ARCH}
    DEPENDS kernel.elf
    USES_TERMINAL
    COMMENT "Debugging mini-os with QEMU + GDB"
)
