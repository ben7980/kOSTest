#include <stdint.h>

#include "arch/cpu.h"
#include "arch/trap.h"
#include "bsp/gic.h"
#include "bsp/timer.h"
#include "bsp/uart.h"
#include "kernel/kprintf.h"
#include "kernel/smp.h"
#include "kernel/thread.h"
#include "kernel/timer.h"
#include "kernel/trap.h"

void irq_dispatch(struct trap_frame *tf)
{
    (void)tf;
    uint32_t intid = gic_ack();

    if (intid >= 1020) {
        return;
    }

    if (intid < 16U) {
        smp_ipi_handler(intid);
        gic_eoi(intid);
        return;
    }

    if (intid == IRQ_TIMER_PHYS) {
        timer_irq_handler();
    } else if (intid == IRQ_UART0) {
        uart_irq_handler();
    } else {
        kprintf("[mini-os] unexpected IRQ %u\n", intid);
    }

    gic_eoi(intid);

    if (intid == IRQ_TIMER_PHYS) {
        /* 先处理到期软件定时器，再进入调度 tick。 / Service due soft timers before scheduler tick. */
        soft_timer_tick(timer_get_ticks());
        thread_tick();
    } else if (intid == IRQ_UART0) {
        /* UART ISR only wakes READY tasks; preemption happens after EOI.
         * UART ISR 只唤醒 READY 任务；抢占在 EOI 之后执行。 */
        thread_irq_preempt();
    }
}

void exception_dispatch(struct trap_frame *tf, uint64_t vector_id)
{
    static const char *const kinds[4] = { "sync", "irq", "fiq", "serror" };
    uint64_t esr = arch_read_esr_el1();
    uint64_t far = arch_read_far_el1();

    kprintf("\n[mini-os] UNEXPECTED EXCEPTION vector=%llu type=%s\n",
            (unsigned long long)vector_id, kinds[vector_id & 3U]);
    kprintf("[mini-os] ESR_EL1=0x%llx ELR_EL1=0x%llx FAR_EL1=0x%llx SPSR_EL1=0x%llx\n",
            (unsigned long long)esr,
            (unsigned long long)tf->elr_el1,
            (unsigned long long)far,
            (unsigned long long)tf->spsr_el1);
    kprintf("[mini-os] x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx\n",
            (unsigned long long)tf->x[0], (unsigned long long)tf->x[1],
            (unsigned long long)tf->x[2], (unsigned long long)tf->x[3]);
    kprintf("[mini-os] System halted.\n");

    for (;;) {
        arch_wfi();
    }
}
