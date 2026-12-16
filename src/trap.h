#ifndef MINI_OS_TRAP_H
#define MINI_OS_TRAP_H

#include <stdint.h>

/* 与 vectors.S 保存现场的顺序严格对应 */
struct trap_frame {
    uint64_t x[31];
    uint64_t elr_el1;
    uint64_t spsr_el1;
};

void vectors_init(void);
void irq_enable(void);
void irq_disable(void);

void irq_dispatch(struct trap_frame *tf);
void exception_dispatch(struct trap_frame *tf, uint64_t vector_id);

#endif
