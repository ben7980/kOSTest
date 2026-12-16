#ifndef MINI_OS_ARCH_CONTEXT_H
#define MINI_OS_ARCH_CONTEXT_H

#include <stdint.h>

void context_switch(uint64_t **old_sp, uint64_t *new_sp);
void thread_trampoline(void);

#endif
