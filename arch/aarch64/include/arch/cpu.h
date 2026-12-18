#ifndef MINI_OS_ARCH_CPU_H
#define MINI_OS_ARCH_CPU_H

#include <stdbool.h>
#include <stdint.h>

#include "arch/secondary_defs.h"

struct thread;

/*
 * 每核本地状态通过 TPIDR_EL1 定位；id 来自 PSCI context_id，online 在从核完成
 * GIC/MMU 与异常向量初始化后置位，供启动 CPU 和诊断读取。
 * Per-CPU state is located through TPIDR_EL1; id comes from the PSCI context_id,
 * and online is set after a secondary finishes GIC/MMU/vector initialization.
 */
struct cpu_local {
    uint32_t id;
    volatile uint32_t online;
    uint32_t irq_nest;
    volatile uint32_t need_resched;
    uint32_t timer_context;
    uint32_t handled_work_seq;
    struct thread *current;
    uint64_t *bootstrap_sp;
    volatile uint32_t ipi_rx;
    volatile uint32_t ipi_tx;
} __attribute__((aligned(64)));

void arch_cpu_local_init(uint32_t id);
struct cpu_local *arch_cpu_local(void);
struct cpu_local *arch_cpu_local_for(uint32_t id);
uint32_t arch_cpu_id(void);

static inline void arch_wfi(void)
{
    __asm__ volatile("wfi" ::: "memory");
}

#endif
