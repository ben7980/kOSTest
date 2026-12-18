#ifndef MINI_OS_BSP_GIC_H
#define MINI_OS_BSP_GIC_H

#include <stdint.h>

#define GIC_SGI_IPI_PING 0U
#define GIC_SGI_IPI_PONG 1U
#define GIC_SGI_SMP_WORK 2U

void gic_init(void);
/* 初始化当前 CPU 的 banked GICv2 CPU interface 并使能 SGI 0-15。
 * Initialize the current CPU's banked GICv2 CPU interface and enable SGI 0-15. */
void gic_init_cpu(uint32_t cpu_id);
/* 向 target_mask 指定的 CPU 发送 SGI；GICv2 目标列表最多 8 核。
 * Send an SGI to CPUs selected by target_mask; GICv2 target list supports up to 8 CPUs. */
void gic_send_sgi(uint8_t target_mask, uint32_t sgi);
uint32_t gic_ack(void);
void gic_eoi(uint32_t intid);
void gic_enable_irq(uint32_t intid);

#endif
