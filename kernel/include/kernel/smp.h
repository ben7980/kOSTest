#ifndef MINI_OS_KERNEL_SMP_H
#define MINI_OS_KERNEL_SMP_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*smp_work_fn_t)(void *arg);

/* 通过 PSCI 启动可用从核并返回在线 CPU 数；启动 CPU 始终在线。
 * Bring up available secondary CPUs via PSCI and return the online count; the boot CPU is always online. */
uint32_t smp_init(void);
uint32_t smp_online_mask(void);
uint32_t smp_online_count(void);

/*
 * 在所有在线 CPU 上并行执行非阻塞 work 函数：从核通过 SGI 唤醒并报告完成，
 * 启动 CPU 在本地执行后等待所有目标从核完成。返回实际参与执行的 CPU 数。
 * Run a non-blocking work function on every online CPU: secondaries are woken by SGI
 * and report completion while the boot CPU runs locally and waits. Returns participants.
 */
uint32_t smp_parallel_run(smp_work_fn_t fn, void *arg);

/*
 * 向所有在线从核发送 ping SGI 并等待它们回送 pong SGI；返回是否全部完成。
 * Send ping SGIs to online secondaries and wait for pong SGIs; true when all respond.
 */
bool smp_ipi_ping_all(uint32_t *sent_out, uint32_t *pong_out);

/* 由 IRQ 分发器在 EOI 前调用，处理 SGI ping/pong 与 work 唤醒。
 * Called by the IRQ dispatcher before EOI to handle SGI ping/pong and work wakeups. */
void smp_ipi_handler(uint32_t intid);

/* PSCI CPU_ON 的固定入口；context_id 即逻辑 CPU id。
 * Fixed PSCI CPU_ON entry point; context_id is the logical CPU id. */
void smp_secondary_main(uint64_t cpu_id);

/* 打印在线掩码、每核 IPI 计数和 work 序号。 / Print online mask, per-CPU IPI counters, and work seq. */
void smp_diag_print(void);

#endif
