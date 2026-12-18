#include <stdint.h>

#include "arch/barrier.h"
#include "arch/mmu.h"

#define MMU_MAIR_ATTR0_NORMAL_WBWA 0xFFULL
#define MMU_MAIR_ATTR1_DEVICE_NGNRNE 0x00ULL
#define MMU_MAIR_VALUE (MMU_MAIR_ATTR0_NORMAL_WBWA | (MMU_MAIR_ATTR1_DEVICE_NGNRNE << 8))

#define MMU_DESC_BLOCK 0x1ULL
#define MMU_DESC_ATTR_INDX(idx) ((uint64_t)(idx) << 2)
#define MMU_DESC_SH_INNER (0x3ULL << 8)
#define MMU_DESC_AF (0x1ULL << 10)
#define MMU_DESC_PXN (0x1ULL << 53)
#define MMU_DESC_UXN (0x1ULL << 54)
#define MMU_L1_BLOCK_ADDR_MASK 0x0000FFFFC0000000ULL
#define MMU_IDENTITY_RAM_BASE 0x40000000ULL

#define MMU_TCR_T0SZ_39BIT 25ULL
#define MMU_TCR_T1SZ_39BIT 25ULL
#define MMU_TCR_IRGN0_WBWA (0x1ULL << 8)
#define MMU_TCR_ORGN0_WBWA (0x1ULL << 10)
#define MMU_TCR_SH0_INNER (0x3ULL << 12)
#define MMU_TCR_EPD1 (0x1ULL << 23)
#define MMU_TCR_IRGN1_WBWA (0x1ULL << 24)
#define MMU_TCR_ORGN1_WBWA (0x1ULL << 26)
#define MMU_TCR_SH1_INNER (0x3ULL << 28)
#define MMU_TCR_TG1_4KB (0x2ULL << 30)
#define MMU_TCR_IPS_40BIT (0x2ULL << 32)
#define MMU_TCR_VALUE (MMU_TCR_T0SZ_39BIT | (MMU_TCR_T1SZ_39BIT << 16) | \
                       MMU_TCR_IRGN0_WBWA | MMU_TCR_ORGN0_WBWA | MMU_TCR_SH0_INNER | \
                       MMU_TCR_EPD1 | MMU_TCR_IRGN1_WBWA | MMU_TCR_ORGN1_WBWA | \
                       MMU_TCR_SH1_INNER | MMU_TCR_TG1_4KB | MMU_TCR_IPS_40BIT)

#define MMU_SCTLR_M 0x1ULL
#define MMU_SCTLR_C (0x1ULL << 2)
#define MMU_SCTLR_I (0x1ULL << 12)
#define MMU_SCTLR_WXN (0x1ULL << 19)

static inline uint64_t mmu_read_sctlr_el1(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, sctlr_el1" : "=r"(value) :: "memory");
    return value;
}

#if MINI_OS_MMU_EXPERIMENT
static uint64_t ttbr0_l1[512] __attribute__((aligned(4096)));

static inline void mmu_write_mair_el1(uint64_t value)
{
    __asm__ volatile("msr mair_el1, %0" :: "r"(value) : "memory");
}

static inline void mmu_write_tcr_el1(uint64_t value)
{
    __asm__ volatile("msr tcr_el1, %0" :: "r"(value) : "memory");
}

static inline void mmu_write_ttbr0_el1(uint64_t value)
{
    __asm__ volatile("msr ttbr0_el1, %0" :: "r"(value) : "memory");
}

static inline void mmu_write_ttbr1_el1(uint64_t value)
{
    __asm__ volatile("msr ttbr1_el1, %0" :: "r"(value) : "memory");
}

static inline void mmu_write_sctlr_el1(uint64_t value)
{
    __asm__ volatile("msr sctlr_el1, %0" :: "r"(value) : "memory");
}

static inline void mmu_tlb_invalidate_all(void)
{
    __asm__ volatile(
        "dsb ish\n\t"
        "isb\n\t"
        "tlbi vmalle1\n\t"
        "dsb nsh\n\t"
        "isb"
        ::: "memory");
}

static inline void mmu_sync_context(void)
{
    __asm__ volatile("dsb ish\n\tisb" ::: "memory");
}

static void mmu_enable_static_map(void)
{
    mmu_tlb_invalidate_all();
    mmu_write_mair_el1(MMU_MAIR_VALUE);
    mmu_write_tcr_el1(MMU_TCR_VALUE);
    mmu_write_ttbr0_el1((uint64_t)(uintptr_t)ttbr0_l1);
    mmu_write_ttbr1_el1(0);
    mmu_sync_context();
    mmu_tlb_invalidate_all();

    uint64_t sctlr = mmu_read_sctlr_el1();
    sctlr &= ~MMU_SCTLR_WXN;
    sctlr |= MMU_SCTLR_M | MMU_SCTLR_C | MMU_SCTLR_I;
    mmu_write_sctlr_el1(sctlr);
    mmu_sync_context();
}
#endif

/*
 * Stage 11 QEMU identity-map experiment: two 1 GiB L1 blocks.
 * [0x00000000,0x40000000) is Device-nGnRnE (Attr1, PXN/UXN); the 1 GiB window
 * at 0x40000000 containing kernel, stacks, and RAM is Normal WBWA inner-shareable
 * (Attr0). 第 11 阶段 QEMU 恒等映射实验：两个 1 GiB L1 块；低地址窗口使用
 * Attr1 Device-nGnRnE（PXN/UXN），包含内核、栈与 RAM 的 0x40000000 起始窗口
 * 使用 Attr0 Normal WBWA 内共享。
 */
void arch_mmu_init(void)
{
#if MINI_OS_MMU_EXPERIMENT
    ttbr0_l1[0] = (MMU_DESC_BLOCK | MMU_DESC_AF |
                   MMU_DESC_ATTR_INDX(1) | MMU_DESC_PXN | MMU_DESC_UXN);
    ttbr0_l1[1] = ((MMU_IDENTITY_RAM_BASE & MMU_L1_BLOCK_ADDR_MASK) |
                   MMU_DESC_BLOCK | MMU_DESC_AF | MMU_DESC_SH_INNER |
                   MMU_DESC_ATTR_INDX(0));
    for (uint32_t i = 2; i < 512; i++) {
        ttbr0_l1[i] = 0;
    }

    mmu_enable_static_map();
#endif
}

void arch_mmu_init_secondary(void)
{
#if MINI_OS_MMU_EXPERIMENT
    arch_dsb_sy();
    mmu_enable_static_map();
#endif
}

bool arch_mmu_enabled(void)
{
    return (mmu_read_sctlr_el1() & MMU_SCTLR_M) != 0;
}
