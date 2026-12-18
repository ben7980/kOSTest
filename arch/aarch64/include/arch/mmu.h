#ifndef MINI_OS_ARCH_MMU_H
#define MINI_OS_ARCH_MMU_H

#include <stdbool.h>

/*
 * Stage 11 MMU groundwork. arch_mmu_init() is a no-op unless the build enables
 * MINI_OS_MMU_EXPERIMENT; the experiment installs a static identity map that
 * distinguishes Normal and Device memory attributes.
 * 第 11 阶段 MMU 基础钩子。仅在构建启用 MINI_OS_MMU_EXPERIMENT 时安装区分
 * Normal 与 Device 属性的静态恒等映射，否则保持关闭且不触碰系统寄存器。
 */
void arch_mmu_init(void);
bool arch_mmu_enabled(void);
/* 从核启用与启动 CPU 相同的静态恒等映射（未开启实验时为空操作）。
 * Enable the same static identity map on a secondary (no-op when experiment is off). */
void arch_mmu_init_secondary(void);

#endif
