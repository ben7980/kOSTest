#include <stdint.h>
#include "gic.h"
#include "timer.h"

/* QEMU virt 默认 GICv2：GICD @ 0x08000000, GICC @ 0x08010000 */
#define GICD_BASE        0x08000000UL
#define GICC_BASE        0x08010000UL

#define GICD_CTLR        (*(volatile uint32_t *)(GICD_BASE + 0x000))
#define GICD_ISENABLER0  (*(volatile uint32_t *)(GICD_BASE + 0x100))
#define GICD_ICFGR1      (*(volatile uint32_t *)(GICD_BASE + 0xC04))
#define GICD_IPRIORITY   ((volatile uint8_t *)(GICD_BASE + 0x400))

#define GICC_CTLR        (*(volatile uint32_t *)(GICC_BASE + 0x000))
#define GICC_PMR         (*(volatile uint32_t *)(GICC_BASE + 0x004))
#define GICC_IAR         (*(volatile uint32_t *)(GICC_BASE + 0x00C))
#define GICC_EOIR        (*(volatile uint32_t *)(GICC_BASE + 0x010))

void gic_enable_irq(uint32_t intid)
{
    if (intid < 32) {
        volatile uint8_t *prio = GICD_IPRIORITY + intid;
        *prio = 0x80;
        GICD_ISENABLER0 = 1U << intid;
    }
}

void gic_init(void)
{
    GICD_CTLR = 0;
    GICC_CTLR = 0;

    /* 将定时器 PPI 30 配置为电平触发（ICFGR1 中 INTID 30 占 bit 29:28） */
    GICD_ICFGR1 &= ~(3U << 28);

    gic_enable_irq(IRQ_TIMER_PHYS);

    GICD_CTLR = 1;
    GICC_PMR = 0xFF;
    GICC_CTLR = 1;

    __asm__ volatile("dsb sy\n\tdsb sy\n\tisb" ::: "memory");
}

uint32_t gic_ack(void)
{
    uint32_t intid = GICC_IAR & 0x3FFU;
    __asm__ volatile("dsb sy" ::: "memory");
    return intid;
}

void gic_eoi(uint32_t intid)
{
    GICC_EOIR = intid;
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}
