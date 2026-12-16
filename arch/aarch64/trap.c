#include <stdint.h>

#include "arch/barrier.h"
#include "arch/trap.h"

extern char vector_table[];

void arch_trap_init(void)
{
    uint64_t vbar = (uint64_t)vector_table;
    __asm__ volatile("msr vbar_el1, %0" :: "r"(vbar) : "memory");
    arch_isb();
}

uint64_t arch_read_esr_el1(void)
{
    uint64_t value;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(value));
    return value;
}

uint64_t arch_read_far_el1(void)
{
    uint64_t value;
    __asm__ volatile("mrs %0, far_el1" : "=r"(value));
    return value;
}
