# AArch64 architecture layer
set(ARCH_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/boot.S
    ${CMAKE_CURRENT_LIST_DIR}/vectors.S
    ${CMAKE_CURRENT_LIST_DIR}/context.S
    ${CMAKE_CURRENT_LIST_DIR}/smp_entry.S
    ${CMAKE_CURRENT_LIST_DIR}/cpu.c
    ${CMAKE_CURRENT_LIST_DIR}/irq.c
    ${CMAKE_CURRENT_LIST_DIR}/psci.c
    ${CMAKE_CURRENT_LIST_DIR}/trap.c
    ${CMAKE_CURRENT_LIST_DIR}/mmu.c
)

set(ARCH_INCLUDE_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/include
)

set(ARCH_C_FLAGS -mgeneral-regs-only)
set(ARCH_ASM_FLAGS)
set(ARCH_QEMU_PROGRAM qemu-system-aarch64)
set(ARCH_GDB_PROGRAM gdb-multiarch)
