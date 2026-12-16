#ifndef MINI_OS_BSP_TIMER_H
#define MINI_OS_BSP_TIMER_H

#include <stdint.h>

#define TIMER_HZ 100
#define IRQ_TIMER_PHYS 30

void timer_init(void);
uint64_t timer_get_ticks(void);
uint64_t timer_hz(void);
void timer_irq_handler(void);

#endif
