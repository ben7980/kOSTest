#ifndef MINI_OS_ARCH_CPU_H
#define MINI_OS_ARCH_CPU_H

static inline void arch_wfi(void)
{
    __asm__ volatile("wfi" ::: "memory");
}

#endif
