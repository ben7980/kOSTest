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
#define GICD_SGIR        (*(volatile uint32_t *)(BOARD_GICD_BASE + 0xF00))
#define GICD_IPRIORITY   ((volatile uint8_t *)(BOARD_GICD_BASE + 0x400))
/* GICD_ITARGETSR 对 SPI 的字节偏移为 0x800 + INTID，用于指定目标 CPU 位图。
 * For SPIs GICD_ITARGETSR is byte-addressed at 0x800 + INTID and holds the target CPU bitmap. */
#define GICD_ITARGETSR   ((volatile uint8_t *)(BOARD_GICD_BASE + 0x800))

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

void gic_init_cpu(uint32_t cpu_id)
{
    (void)cpu_id;

    GICC_PMR = 0xFF;
    GICC_CTLR = 1;

    /* SGI 的 priority/enable 在 GICv2 中按 CPU banked；每核都需使能 IPI 源。
     * SGI priority/enable are banked per CPU in GICv2; each core enables its IPI sources. */
    for (uint32_t i = 0; i < 16U; i++) {
        GICD_IPRIORITY[i] = 0x80;
    }
    GICD_ISENABLER0 |= 0x0000FFFFU;

    arch_dsb_sy();
    arch_isb();
}

void gic_send_sgi(uint8_t target_mask, uint32_t sgi)
{
    if (target_mask == 0U || sgi >= 16U) {
        return;
    }

    arch_dsb_sy();
    GICD_SGIR = ((uint32_t)target_mask << 16) | (sgi & 0xFU);
    arch_dsb_sy_isb();
}

void gic_init(void)
{
    GICD_CTLR = 0;
    GICC_CTLR = 0;

    /* 定时器 PPI30 与 UART0 SPI1（INTID33）均配置为电平触发。
     * Timer PPI30 and UART0 SPI1 (INTID33) are both configured level-triggered. */
    GICD_ICFGR1 &= ~(3U << 28);
    GICD_ICFGR2 &= ~(3U << 2);

    /* 将 UART0 SPI 固定路由到启动 CPU0，避免多核下 SPI 目标位图未定义导致输入中断丢失。
     * Route UART0 SPI to boot CPU0 so undefined SPI target masks on SMP do not drop RX IRQs. */
    GICD_ITARGETSR[IRQ_UART0] = 0x01U;

    gic_enable_irq(IRQ_TIMER_PHYS);
    gic_enable_irq(IRQ_UART0);

    arch_dsb_sy();
    GICD_CTLR = 1;
    gic_init_cpu(0);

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
