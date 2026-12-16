#include <stdint.h>
#include "gic.h"
#include "kprintf.h"
#include "thread.h"
#include "timer.h"
#include "trap.h"

extern char vector_table[];

void vectors_init(void)
{
    uint64_t vbar = (uint64_t)vector_table;
    __asm__ volatile("msr vbar_el1, %0\n\tisb" :: "r"(vbar) : "memory");
}

void irq_enable(void)
{
    __asm__ volatile("msr daifclr, #2\n\tisb" ::: "memory");
}

void irq_disable(void)
{
    __asm__ volatile("msr daifset, #2\n\tisb" ::: "memory");
}

void irq_dispatch(struct trap_frame *tf)
{
    (void)tf;
    uint32_t intid = gic_ack();

    if (intid >= 1020) {
        return;
    }

    if (intid == IRQ_TIMER_PHYS) {
        timer_irq_handler();
    } else {
        kprintf("[mini-os] unexpected IRQ %u\n", intid);
    }

    gic_eoi(intid);

    if (intid == IRQ_TIMER_PHYS) {
        thread_tick();
    }
}

void exception_dispatch(struct trap_frame *tf, uint64_t vector_id)
{
    static const char *const kinds[4] = { "sync", "irq", "fiq", "serror" };
    uint64_t esr;
    uint64_t far;

    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el1" : "=r"(far));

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
        __asm__ volatile("wfi");
    }
}
