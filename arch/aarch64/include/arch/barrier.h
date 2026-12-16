#ifndef MINI_OS_ARCH_BARRIER_H
#define MINI_OS_ARCH_BARRIER_H

static inline void arch_dsb_sy(void)
{
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void arch_isb(void)
{
    __asm__ volatile("isb" ::: "memory");
}

static inline void arch_dsb_sy_isb(void)
{
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

#endif
