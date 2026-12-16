#ifndef MINI_OS_BSP_BOARD_H
#define MINI_OS_BSP_BOARD_H

/* QEMU virt：RAM 起始 0x40000000，CMake 以 -m 128M 启动 */
#define BOARD_RAM_START         0x40000000UL
#define BOARD_RAM_SIZE          (128UL * 1024UL * 1024UL)
#define BOARD_RAM_END           (BOARD_RAM_START + BOARD_RAM_SIZE)
#define BOARD_RAM_RESERVED_TOP  (1UL * 1024UL * 1024UL)

#define BOARD_UART0_BASE        0x09000000UL
#define BOARD_GICD_BASE         0x08000000UL
#define BOARD_GICC_BASE         0x08010000UL

void board_init(void);

#endif
