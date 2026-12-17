#ifndef MINI_OS_ARCH_IRQ_H
#define MINI_OS_ARCH_IRQ_H

#include <stdbool.h>
#include <stdint.h>

static inline void arch_irq_enable(void)
{
    __asm__ volatile("msr daifclr, #2\n\tisb" ::: "memory");
}

static inline void arch_irq_disable(void)
{
    __asm__ volatile("msr daifset, #2\n\tisb" ::: "memory");
}

struct irq_state {
    uint64_t daif;
    uint32_t nest;
};

typedef struct irq_state irq_state_t;

struct irq_state arch_irq_save(void);
void arch_irq_restore(struct irq_state state);
uint32_t arch_irq_nest(void);
void arch_irq_nest_set(uint32_t nest);

static inline bool arch_irq_enabled(void)
{
    uint64_t daif;

    __asm__ volatile("mrs %0, daif" : "=r"(daif) :: "memory");
    return (daif & (1ULL << 7)) == 0;
}

/* 通用名称别名：对应需求中的 irq_save()/irq_restore()。 */
static inline irq_state_t irq_save(void)
{
    return arch_irq_save();
}

static inline void irq_restore(irq_state_t state)
{
    arch_irq_restore(state);
}

#endif
