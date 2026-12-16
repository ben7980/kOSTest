#ifndef MINI_OS_KERNEL_TRAP_H
#define MINI_OS_KERNEL_TRAP_H

#include <stdint.h>

#include "arch/trap.h"

void irq_dispatch(struct trap_frame *tf);
void exception_dispatch(struct trap_frame *tf, uint64_t vector_id);

#endif
