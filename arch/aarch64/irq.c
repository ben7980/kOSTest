#include <stddef.h>

#include "arch/cpu.h"
#include "arch/irq.h"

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

/*
 * IRQ 嵌套计数是每核状态：从核通过 IPI 进入 irq_dispatch() 时也会使用
 * arch_irq_save()/arch_irq_restore()，不能与启动 CPU 共享一个全局深度。
 * IRQ nesting is per-CPU: secondaries enter irq_dispatch() through IPIs and use
 * arch_irq_save()/arch_irq_restore(), so they must not share boot CPU depth.
 */
static inline uint32_t irq_nest_get(void)
{
    struct cpu_local *cpu = arch_cpu_local();
    return cpu != NULL ? cpu->irq_nest : 0U;
}

static inline void irq_nest_put(uint32_t nest)
{
    struct cpu_local *cpu = arch_cpu_local();
    if (cpu != NULL) {
        cpu->irq_nest = nest;
    }
}

struct irq_state arch_irq_save(void)
{
    struct irq_state state = {
        .daif = read_daif(),
        .nest = irq_nest_get(),
    };

    arch_irq_disable();
    irq_nest_put(state.nest + 1U);
    return state;
}

void arch_irq_restore(struct irq_state state)
{
    uint32_t nest = irq_nest_get();

    if (nest == 0) {
        /* 非配对 restore：只恢复 DAIF，不产生负计数。
         * Unpaired restore: restore DAIF only and never underflow the count. */
        write_daif(state.daif);
        return;
    }

    nest--;
    irq_nest_put(nest);
    if (nest == 0) {
        write_daif(state.daif);
    } else {
        /* 仍有外层 guard，保持 IRQ 关闭。 / Outer guard remains active. */
        arch_irq_disable();
    }
}

uint32_t arch_irq_nest(void)
{
    return irq_nest_get();
}

void arch_irq_nest_set(uint32_t nest)
{
    irq_nest_put(nest);
}
