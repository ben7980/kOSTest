#ifndef MINI_OS_ARCH_IRQ_H
#define MINI_OS_ARCH_IRQ_H

static inline void arch_irq_enable(void)
{
    __asm__ volatile("msr daifclr, #2\n\tisb" ::: "memory");
}

static inline void arch_irq_disable(void)
{
    __asm__ volatile("msr daifset, #2\n\tisb" ::: "memory");
}

#endif
