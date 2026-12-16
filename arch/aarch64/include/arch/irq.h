#ifndef MINI_OS_ARCH_IRQ_H
#define MINI_OS_ARCH_IRQ_H

#include <stdint.h>

static inline void arch_irq_enable(void)
{
    __asm__ volatile("msr daifclr, #2\n\tisb" ::: "memory");
}

static inline void arch_irq_disable(void)
{
    __asm__ volatile("msr daifset, #2\n\tisb" ::: "memory");
}

static inline uint64_t arch_irq_save(void)
{
    uint64_t flags;

    __asm__ volatile("mrs %0, daif" : "=r"(flags) :: "memory");
    arch_irq_disable();
    return flags;
}

static inline void arch_irq_restore(uint64_t flags)
{
    __asm__ volatile("msr daif, %0\n\tisb" :: "r"(flags) : "memory");
}

#endif
