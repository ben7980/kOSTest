#ifndef MINI_OS_BSP_GIC_H
#define MINI_OS_BSP_GIC_H

#include <stdint.h>

void gic_init(void);
uint32_t gic_ack(void);
void gic_eoi(uint32_t intid);
void gic_enable_irq(uint32_t intid);

#endif
