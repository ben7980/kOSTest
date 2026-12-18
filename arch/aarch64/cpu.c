#include <stddef.h>
#include <stdint.h>

#include "arch/barrier.h"
#include "arch/cpu.h"

static struct cpu_local cpu_locals[ARCH_MAX_CPUS] __attribute__((aligned(64)));

void arch_cpu_local_init(uint32_t id)
{
    if (id >= ARCH_MAX_CPUS) {
        return;
    }

    struct cpu_local *cpu = &cpu_locals[id];
    cpu->id = id;
    cpu->online = 0U;
    cpu->irq_nest = 0U;
    cpu->need_resched = 0U;
    cpu->timer_context = 0U;
    cpu->handled_work_seq = 0U;
    cpu->current = NULL;
    cpu->bootstrap_sp = NULL;
    cpu->ipi_rx = 0U;
    cpu->ipi_tx = 0U;

    uint64_t value = (uint64_t)(uintptr_t)cpu;
    __asm__ volatile("msr tpidr_el1, %0" :: "r"(value) : "memory");
    arch_isb();
}

struct cpu_local *arch_cpu_local(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, tpidr_el1" : "=r"(value) :: "memory");
    return (struct cpu_local *)(uintptr_t)value;
}

struct cpu_local *arch_cpu_local_for(uint32_t id)
{
    if (id >= ARCH_MAX_CPUS) {
        return NULL;
    }
    return &cpu_locals[id];
}

uint32_t arch_cpu_id(void)
{
    struct cpu_local *cpu = arch_cpu_local();
    return cpu != NULL ? cpu->id : 0U;
}
