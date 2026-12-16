#include <stdint.h>

#include "arch/barrier.h"
#include "bsp/timer.h"

static uint64_t tick_interval;
static volatile uint64_t ticks;

static uint64_t read_cntfrq(void)
{
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static void write_cntp_tval(uint64_t v)
{
    __asm__ volatile("msr cntp_tval_el0, %0" :: "r"(v));
}

static void write_cntp_ctl(uint64_t v)
{
    __asm__ volatile("msr cntp_ctl_el0, %0" :: "r"(v));
}

void timer_init(void)
{
    uint64_t freq = read_cntfrq();
    if (freq == 0) {
        freq = 62500000ULL;
    }

    tick_interval = freq / TIMER_HZ;
    if (tick_interval == 0) {
        tick_interval = 1;
    }

    write_cntp_ctl(0);
    write_cntp_tval(tick_interval);
    /* ENABLE=1, IMASK=0 */
    write_cntp_ctl(1);
    arch_isb();
}

uint64_t timer_get_ticks(void)
{
    return ticks;
}

uint64_t timer_hz(void)
{
    return TIMER_HZ;
}

void timer_irq_handler(void)
{
    /* 重新装载 TVAL：同时清除 ISTATUS 并开始下一个 10ms 周期 */
    write_cntp_tval(tick_interval);
    ticks++;
}
