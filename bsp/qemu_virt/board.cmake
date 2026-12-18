# QEMU virt board layer
set(BOARD_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/board.c
    ${CMAKE_CURRENT_LIST_DIR}/uart.c
    ${CMAKE_CURRENT_LIST_DIR}/gic.c
    ${CMAKE_CURRENT_LIST_DIR}/timer.c
)

set(BOARD_INCLUDE_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/include
)

set(BOARD_LINKER_SCRIPT
    ${CMAKE_CURRENT_LIST_DIR}/linker.ld
)

set(BOARD_QEMU_MACHINE "virt,gic-version=2")
set(BOARD_QEMU_CPU "cortex-a72")
set(BOARD_QEMU_MEMORY "128M")
set(BOARD_QEMU_SMP "4" CACHE STRING "QEMU SMP CPU count (default 4, override with -DBOARD_QEMU_SMP=1)")
