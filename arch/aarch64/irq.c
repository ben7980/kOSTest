#include "arch/irq.h"

static uint32_t irq_nest;

static inline uint64_t read_daif(void)
{
    uint64_t daif;

    __asm__ volatile("mrs %0, daif" : "=r"(daif) :: "memory");
    return daif;
}

static inline void write_daif(uint64_t daif)
{
    __asm__ volatile("msr daif, %0\n\tisb" :: "r"(daif) : "memory");
}

struct irq_state arch_irq_save(void)
{
    struct irq_state state = {
        .daif = read_daif(),
        .nest = irq_nest,
    };

    arch_irq_disable();
    irq_nest++;
    return state;
}

void arch_irq_restore(struct irq_state state)
{
    if (irq_nest == 0) {
        /* 非配对 restore：只恢复 DAIF，不产生负计数。 */
        write_daif(state.daif);
        return;
    }

    irq_nest--;
    if (irq_nest == 0) {
        write_daif(state.daif);
    } else {
        /* 仍有外层 guard，保持 IRQ 关闭。 */
        arch_irq_disable();
    }
}

uint32_t arch_irq_nest(void)
{
    return irq_nest;
}

void arch_irq_nest_set(uint32_t nest)
{
    irq_nest = nest;
}
