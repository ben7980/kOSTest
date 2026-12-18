#include <stdint.h>

#include "arch/psci.h"

#define PSCI_CPU_ON_64 0xC4000003ULL

/*
 * QEMU virt 的 DTB 声明 PSCI method = "hvc"（无 EL3 固件时由 QEMU 模拟），
 * 因此使用 HVC 调用；带 EL3 固件的真机平台应改用 SMC conduit。
 * QEMU virt's DTB declares PSCI method = "hvc" (QEMU emulates it without EL3),
 * so use HVC here; real hardware with EL3 firmware should use the SMC conduit.
 */
int64_t psci_cpu_on(uint64_t target_cpu, uint64_t entry_point, uint64_t context_id)
{
    register uint64_t x0 __asm__("x0") = PSCI_CPU_ON_64;
    register uint64_t x1 __asm__("x1") = target_cpu;
    register uint64_t x2 __asm__("x2") = entry_point;
    register uint64_t x3 __asm__("x3") = context_id;

    __asm__ volatile(
        "hvc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)
        :
        : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
          "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    return (int64_t)x0;
}
