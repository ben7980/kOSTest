#ifndef MINI_OS_ARCH_ATOMIC_H
#define MINI_OS_ARCH_ATOMIC_H

#include <stdint.h>

/*
 * 裸机环境无 libatomic：用 LDXR/STXR 与 acquire/release LDAR/STLR 实现所需的
 * 32/64 位原子原语，避免 GCC 生成 __aarch64_ldadd/__aarch64_cas 外部辅助调用。
 * Bare-metal builds have no libatomic: use LDXR/STXR and acquire/release LDAR/STLR
 * for the required 32/64-bit operations instead of GCC outline-atomic helpers.
 */

static inline uint32_t arch_atomic_load_acquire_u32(const volatile uint32_t *addr)
{
    uint32_t value;

    __asm__ volatile("ldar %w0, [%1]" : "=r"(value) : "r"(addr) : "memory");
    return value;
}

static inline void arch_atomic_store_release_u32(volatile uint32_t *addr, uint32_t value)
{
    __asm__ volatile("stlr %w0, [%1]" :: "r"(value), "r"(addr) : "memory");
}

static inline uint64_t arch_atomic_load_acquire_u64(const volatile uint64_t *addr)
{
    uint64_t value;

    __asm__ volatile("ldar %0, [%1]" : "=r"(value) : "r"(addr) : "memory");
    return value;
}

static inline void arch_atomic_store_release_u64(volatile uint64_t *addr, uint64_t value)
{
    __asm__ volatile("stlr %0, [%1]" :: "r"(value), "r"(addr) : "memory");
}

static inline uint32_t arch_atomic_exchange_u32(volatile uint32_t *addr, uint32_t value)
{
    uint32_t old;
    uint32_t status;

    __asm__ volatile(
        "1: ldaxr %w0, [%2]\n"
        "   stlxr %w1, %w3, [%2]\n"
        "   cbnz %w1, 1b\n"
        : "=&r"(old), "=&r"(status)
        : "r"(addr), "r"(value)
        : "memory");
    return old;
}

static inline uint32_t arch_atomic_fetch_add_u32(volatile uint32_t *addr, uint32_t value)
{
    uint32_t old;
    uint32_t updated;
    uint32_t status;

    __asm__ volatile(
        "1: ldaxr %w0, [%3]\n"
        "   add %w1, %w0, %w4\n"
        "   stlxr %w2, %w1, [%3]\n"
        "   cbnz %w2, 1b\n"
        : "=&r"(old), "=&r"(updated), "=&r"(status)
        : "r"(addr), "r"(value)
        : "memory");
    return old;
}

static inline uint32_t arch_atomic_fetch_or_u32(volatile uint32_t *addr, uint32_t value)
{
    uint32_t old;
    uint32_t updated;
    uint32_t status;

    __asm__ volatile(
        "1: ldaxr %w0, [%3]\n"
        "   orr %w1, %w0, %w4\n"
        "   stlxr %w2, %w1, [%3]\n"
        "   cbnz %w2, 1b\n"
        : "=&r"(old), "=&r"(updated), "=&r"(status)
        : "r"(addr), "r"(value)
        : "memory");
    return old;
}

static inline uint64_t arch_atomic_fetch_add_u64(volatile uint64_t *addr, uint64_t value)
{
    uint64_t old;
    uint64_t updated;
    uint32_t status;

    __asm__ volatile(
        "1: ldaxr %0, [%3]\n"
        "   add %1, %0, %4\n"
        "   stlxr %w2, %1, [%3]\n"
        "   cbnz %w2, 1b\n"
        : "=&r"(old), "=&r"(updated), "=&r"(status)
        : "r"(addr), "r"(value)
        : "memory");
    return old;
}

#endif
