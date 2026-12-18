#ifndef MINI_OS_ARCH_PSCI_H
#define MINI_OS_ARCH_PSCI_H

#include <stdint.h>

#define PSCI_RET_SUCCESS 0
#define PSCI_RET_NOT_SUPPORTED (-1)
#define PSCI_RET_INVALID_PARAMETERS (-2)
#define PSCI_RET_ALREADY_ON (-4)
#define PSCI_RET_ON_PENDING (-5)

/*
 * QEMU virt 默认 PSCI 通道为 SMC；CPU_ON 使用 64 位调用约定，entry_point 为
 * 物理地址，从核从该入口以 EL1、IRQ 屏蔽状态启动并携带 context_id 在 x0。
 * QEMU virt uses the SMC PSCI conduit by default; CPU_ON uses the SMC64 ABI,
 * enters EL1 with IRQs masked at the physical entry point, and passes context_id in x0.
 */
int64_t psci_cpu_on(uint64_t target_cpu, uint64_t entry_point, uint64_t context_id);

#endif
