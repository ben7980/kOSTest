#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/irq.h"
#include "bsp/timer.h"
#include "kernel/event.h"
#include "kernel/kprintf.h"
#include "kernel/thread.h"

struct event_waiter {
    struct event_waiter *next;
    struct thread *thread;
    uint32_t mask;
    bool wait_all;
    bool clear_on_exit;
    bool woken;
    uint32_t matched;
};

static bool waiter_satisfied(const struct event_group *group,
                             const struct event_waiter *waiter)
{
    uint32_t matched = group->flags & waiter->mask;

    if (waiter->wait_all) {
        return matched == waiter->mask;
    }
    return matched != 0;
}

static void waiter_append_locked(struct event_group *group, struct event_waiter *waiter)
{
    struct event_waiter **link = &group->waiters;

    while (*link != NULL) {
        link = &(*link)->next;
    }
    waiter->next = NULL;
    *link = waiter;
}

static void waiter_remove_locked(struct event_group *group, struct event_waiter *waiter)
{
    struct event_waiter **link = &group->waiters;

    while (*link != NULL && *link != waiter) {
        link = &(*link)->next;
    }
    if (*link == waiter) {
        *link = waiter->next;
    }
    waiter->next = NULL;
}

/*
 * 每次选择最高优先级且条件满足的等待者；同优先级按入队顺序。
 * Pick the highest-priority satisfied waiter each round; same priority keeps FIFO order.
 */
static void wake_satisfied_locked(struct event_group *group)
{
    for (;;) {
        struct event_waiter *best = NULL;
        struct event_waiter **best_link = NULL;

        for (struct event_waiter **link = &group->waiters; *link != NULL;
             link = &(*link)->next) {
            struct event_waiter *waiter = *link;
            if (waiter->thread == NULL || waiter->thread->state != THREAD_BLOCKED ||
                !waiter_satisfied(group, waiter)) {
                continue;
            }
            if (best == NULL || waiter->thread->priority < best->thread->priority) {
                best = waiter;
                best_link = link;
            }
        }

        if (best == NULL) {
            return;
        }

        *best_link = best->next;
        best->next = NULL;
        uint32_t matched = group->flags & best->mask;
        if (best->clear_on_exit) {
            group->flags &= ~matched;
        }
        best->matched = matched;
        best->woken = true;
        group->wake_count++;
        thread_wake_locked(best->thread);
    }
}

void event_group_init(struct event_group *group)
{
    if (group == NULL) {
        return;
    }
    group->flags = 0;
    group->waiters = NULL;
    group->set_count = 0;
    group->wake_count = 0;
    group->timeout_count = 0;
}

static uint32_t event_group_set_common(struct event_group *group, uint32_t bits,
                                       bool allow_yield)
{
    if (group == NULL) {
        return 0;
    }

    bool can_yield = allow_yield && arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    group->flags |= bits;
    group->set_count++;
    wake_satisfied_locked(group);
    uint32_t flags = group->flags;
    bool need = thread_need_resched();
    irq_restore(state);

    if (can_yield && need && thread_need_resched()) {
        thread_yield();
    }
    return flags;
}

uint32_t event_group_set(struct event_group *group, uint32_t bits)
{
    return event_group_set_common(group, bits, true);
}

uint32_t event_group_set_from_isr(struct event_group *group, uint32_t bits)
{
    /* ISR 安全：只唤醒 READY 线程，调度推迟到 IRQ 退出点。 / Defer scheduling to IRQ exit. */
    return event_group_set_common(group, bits, false);
}

uint32_t event_group_clear(struct event_group *group, uint32_t bits)
{
    if (group == NULL) {
        return 0;
    }

    irq_state_t state = irq_save();
    group->flags &= ~bits;
    uint32_t flags = group->flags;
    irq_restore(state);
    return flags;
}

uint32_t event_group_get(const struct event_group *group)
{
    if (group == NULL) {
        return 0;
    }

    irq_state_t state = irq_save();
    uint32_t flags = group->flags;
    irq_restore(state);
    return flags;
}

bool event_group_wait(struct event_group *group, uint32_t mask, bool wait_all,
                      bool clear_on_exit, uint32_t timeout_ticks, uint32_t *out_bits)
{
    if (out_bits != NULL) {
        *out_bits = 0;
    }
    if (group == NULL || mask == 0) {
        return false;
    }
    if (timeout_ticks != EVENT_NO_WAIT &&
        !thread_blocking_allowed("event_group_wait")) {
        return false;
    }

    bool can_yield = arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    uint32_t matched = group->flags & mask;
    if ((wait_all && matched == mask) || (!wait_all && matched != 0)) {
        if (clear_on_exit) {
            group->flags &= ~matched;
        }
        irq_restore(state);
        if (out_bits != NULL) {
            *out_bits = matched;
        }
        return true;
    }

    if (timeout_ticks == EVENT_NO_WAIT) {
        irq_restore(state);
        return false;
    }

    struct thread *self = thread_current();
    if (self == NULL) {
        irq_restore(state);
        return false;
    }

    struct event_waiter waiter = {
        .next = NULL,
        .thread = self,
        .mask = mask,
        .wait_all = wait_all,
        .clear_on_exit = clear_on_exit,
        .woken = false,
        .matched = 0,
    };
    waiter_append_locked(group, &waiter);

    uint64_t deadline = 0;
    if (timeout_ticks != EVENT_WAIT_FOREVER) {
        deadline = timer_get_ticks() + timeout_ticks;
    }

    bool ok = false;
    for (;;) {
        if (waiter.woken) {
            ok = true;
            break;
        }

        uint64_t now = timer_get_ticks();
        if (timeout_ticks != EVENT_WAIT_FOREVER && now >= deadline) {
            group->timeout_count++;
            break;
        }

        uint32_t remaining = 0;
        if (timeout_ticks != EVENT_WAIT_FOREVER) {
            uint64_t left = deadline - now;
            remaining = left > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)left;
        }

        if (!thread_block_current_locked_timed(remaining)) {
            break;
        }
    }

    if (!waiter.woken) {
        waiter_remove_locked(group, &waiter);
    }
    bool need = thread_need_resched();
    irq_restore(state);

    if (ok && out_bits != NULL) {
        *out_bits = waiter.matched;
    }
    if (can_yield && need && thread_need_resched()) {
        thread_yield();
    }
    return ok;
}

void event_group_diag_print(const char *name, const struct event_group *group)
{
    if (group == NULL) {
        return;
    }

    irq_state_t state = irq_save();
    uint32_t flags = group->flags;
    uint64_t sets = group->set_count;
    uint64_t wakes = group->wake_count;
    uint64_t timeouts = group->timeout_count;
    uint32_t waiters = 0;
    for (const struct event_waiter *w = group->waiters; w != NULL; w = w->next) {
        waiters++;
    }
    irq_restore(state);

    kprintf("[event] %s flags=0x%08x waiters=%u sets=%llu wakes=%llu timeouts=%llu\n",
            name != NULL ? name : "?",
            (unsigned)flags,
            (unsigned)waiters,
            (unsigned long long)sets,
            (unsigned long long)wakes,
            (unsigned long long)timeouts);
}
