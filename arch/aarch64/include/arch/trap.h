#ifndef MINI_OS_ARCH_TRAP_H
#define MINI_OS_ARCH_TRAP_H

#include <stdint.h>

/* 与 vectors.S 保存现场的顺序严格对应 */
struct trap_frame {
    uint64_t x[31];
    uint64_t elr_el1;
    uint64_t spsr_el1;
};

void arch_trap_init(void);
uint64_t arch_read_esr_el1(void);
uint64_t arch_read_far_el1(void);

#endif
