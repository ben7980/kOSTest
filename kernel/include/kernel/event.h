#ifndef MINI_OS_KERNEL_EVENT_H
#define MINI_OS_KERNEL_EVENT_H

#include <stdbool.h>
#include <stdint.h>

struct thread;
struct event_waiter;

#define EVENT_NO_WAIT 0U
#define EVENT_WAIT_FOREVER 0xFFFFFFFFU

/*
 * 事件标志组：32 位 sticky flags，等待者可选择 wait-any/wait-all、有限 tick 超时，
 * 并在成功退出时仅清除本次匹配到的位；等待记录由等待线程栈持有。
 * Event flags: 32 sticky bits; waiters choose wait-any/wait-all, finite tick timeout,
 * and clear only matched bits on successful exit; waiter records live on waiter stacks.
 */
struct event_group {
    uint32_t flags;
    struct event_waiter *waiters;
    uint64_t set_count;
    uint64_t wake_count;
    uint64_t timeout_count;
};

void event_group_init(struct event_group *group);
/*
 * 置位并唤醒所有当前满足条件的等待者（按线程优先级顺序）；返回新 flags。
 * `_from_isr` 只维护状态/唤醒 READY 线程，绝不阻塞或让位。
 * Set bits and wake every currently-satisfied waiter in thread-priority order; returns flags.
 * `_from_isr` only updates state/wakes READY threads and never blocks or yields.
 */
uint32_t event_group_set(struct event_group *group, uint32_t bits);
uint32_t event_group_set_from_isr(struct event_group *group, uint32_t bits);
uint32_t event_group_clear(struct event_group *group, uint32_t bits);
uint32_t event_group_get(const struct event_group *group);
/*
 * 等待 mask 中任意位（wait_all=false）或全部位（wait_all=true）。
 * mask 必须非零；成功时 matched bits 写入 out_bits（可传 NULL）；timeout 为 tick。
 * clear_on_exit 仅在成功时清除 matched bits；超时/无等待不修改 flags。
 * Wait for any (wait_all=false) or all (wait_all=true) bits in mask. mask must be non-zero;
 * successful matched bits are stored in out_bits (optional). clear_on_exit clears only
 * matched bits on success; timeout/no-wait leaves flags untouched.
 */
bool event_group_wait(struct event_group *group, uint32_t mask, bool wait_all,
                      bool clear_on_exit, uint32_t timeout_ticks, uint32_t *out_bits);
void event_group_diag_print(const char *name, const struct event_group *group);

#endif
