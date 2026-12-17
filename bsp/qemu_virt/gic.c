#include <stdint.h>

#include "arch/barrier.h"
#include "bsp/board.h"
#include "bsp/gic.h"
#include "bsp/timer.h"
#include "bsp/uart.h"

#define GICD_CTLR        (*(volatile uint32_t *)(BOARD_GICD_BASE + 0x000))
#define GICD_ISENABLER0  (*(volatile uint32_t *)(BOARD_GICD_BASE + 0x100))
#define GICD_ISENABLER1  (*(volatile uint32_t *)(BOARD_GICD_BASE + 0x104))
#define GICD_ICFGR1      (*(volatile uint32_t *)(BOARD_GICD_BASE + 0xC04))
#define GICD_ICFGR2      (*(volatile uint32_t *)(BOARD_GICD_BASE + 0xC08))
#define GICD_IPRIORITY   ((volatile uint8_t *)(BOARD_GICD_BASE + 0x400))

#define GICC_CTLR        (*(volatile uint32_t *)(BOARD_GICC_BASE + 0x000))
#define GICC_PMR         (*(volatile uint32_t *)(BOARD_GICC_BASE + 0x004))
#define GICC_IAR         (*(volatile uint32_t *)(BOARD_GICC_BASE + 0x00C))
#define GICC_EOIR        (*(volatile uint32_t *)(BOARD_GICC_BASE + 0x010))

void gic_enable_irq(uint32_t intid)
{
    if (intid >= 1020) {
        return;
    }

    volatile uint8_t *prio = GICD_IPRIORITY + intid;
    *prio = 0x80;
    if (intid < 32) {
        GICD_ISENABLER0 = 1U << intid;
    } else if (intid < 64) {
        GICD_ISENABLER1 = 1U << (intid - 32U);
    }
}

void gic_init(void)
{
    GICD_CTLR = 0;
    GICC_CTLR = 0;

    /* 定时器 PPI30 与 UART0 SPI1（INTID33）均配置为电平触发。
     * Timer PPI30 and UART0 SPI1 (INTID33) are both configured level-triggered. */
    GICD_ICFGR1 &= ~(3U << 28);
    GICD_ICFGR2 &= ~(3U << 2);

    gic_enable_irq(IRQ_TIMER_PHYS);
    gic_enable_irq(IRQ_UART0);

    GICD_CTLR = 1;
    GICC_PMR = 0xFF;
    GICC_CTLR = 1;

    arch_dsb_sy();
    arch_dsb_sy();
    arch_isb();
}

uint32_t gic_ack(void)
{
    uint32_t intid = GICC_IAR & 0x3FFU;
    arch_dsb_sy();
    return intid;
}

void gic_eoi(uint32_t intid)
{
    GICC_EOIR = intid;
    arch_dsb_sy_isb();
}
