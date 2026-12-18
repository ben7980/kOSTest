#ifndef MINI_OS_ARCH_SPINLOCK_H
#define MINI_OS_ARCH_SPINLOCK_H

#include <stdbool.h>
#include <stdint.h>

#include "arch/atomic.h"
#include "arch/irq.h"

/*
 * 短临界区自旋锁：acquire/release 保证临界区读写不被重排，WFE/SEV 减少
 * 争用时的忙等功耗。 contended 仅用于诊断，统计发生过争用的获取次数。
 * Short critical-section spinlock with acquire/release ordering and WFE/SEV
 * backoff; contended counts acquisitions that had to wait (diagnostics only).
 */
struct spinlock {
    volatile uint32_t locked;
    volatile uint32_t contended;
};

#define SPINLOCK_INITIALIZER { 0U, 0U }

static inline void spin_lock_init(struct spinlock *lock)
{
    arch_atomic_store_release_u32(&lock->locked, 0U);
    arch_atomic_store_release_u32(&lock->contended, 0U);
}

static inline bool spin_trylock(struct spinlock *lock)
{
    return arch_atomic_exchange_u32(&lock->locked, 1U) == 0U;
}

static inline void spin_lock(struct spinlock *lock)
{
    if (spin_trylock(lock)) {
        return;
    }

    (void)arch_atomic_fetch_add_u32(&lock->contended, 1U);
    for (;;) {
        while (arch_atomic_load_acquire_u32(&lock->locked) != 0U) {
            __asm__ volatile("wfe" ::: "memory");
        }
        if (spin_trylock(lock)) {
            return;
        }
    }
}

static inline void spin_unlock(struct spinlock *lock)
{
    arch_atomic_store_release_u32(&lock->locked, 0U);
    __asm__ volatile("sev" ::: "memory");
}

/* 关本地 IRQ 后取锁；释放时先解锁再恢复 IRQ，避免同核 IRQ 路径死锁。 */
static inline irq_state_t spin_lock_irqsave(struct spinlock *lock)
{
    irq_state_t state = irq_save();
    spin_lock(lock);
    return state;
}

static inline void spin_unlock_irqrestore(struct spinlock *lock, irq_state_t state)
{
    spin_unlock(lock);
    irq_restore(state);
}

#endif
