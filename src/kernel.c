#include <stdint.h>
#include "gic.h"
#include "kprintf.h"
#include "timer.h"
#include "trap.h"
#include "uart.h"

void kmain(void)
{
    uart_init();
    vectors_init();
    gic_init();
    timer_init();

    kprintf("\n");
    kprintf("[mini-os] Hello OS!\n");
    kprintf("[mini-os] Stage 2: exception vectors + GICv2 + generic timer (%llu Hz).\n",
            (unsigned long long)timer_hz());
    kprintf("[mini-os] IRQ enabled; printing tick every 1 second (Ctrl-A X to quit).\n");

    irq_enable();

    const uint64_t hz = timer_hz();
    uint64_t last_tick = timer_get_ticks();
    uint64_t tick_no = 0;
    uint64_t main_loops = 0;

    for (;;) {
        main_loops++;
        __asm__ volatile("wfi");

        uint64_t now = timer_get_ticks();
        if (now - last_tick >= hz) {
            last_tick = now;
            tick_no++;
            kprintf("[mini-os] tick = %llu (main_loops = %llu)\n",
                    (unsigned long long)tick_no,
                    (unsigned long long)main_loops);
        }
    }
}
