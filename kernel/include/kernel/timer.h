#ifndef MINI_OS_KERNEL_TIMER_H
#define MINI_OS_KERNEL_TIMER_H

#include <stdbool.h>
#include <stdint.h>

#define MAX_SOFT_TIMERS 8U
#define SOFT_TIMER_ID_INVALID (-1)

/*
 * 软件定时器回调上下文：
 * - SOFTIRQ：在定时器 IRQ 的 bottom-half 中直接执行，IRQ 关闭，回调必须短小且不可阻塞。
 * - THREAD ：由高优先级 timer service 线程执行，可阻塞，但受调度延迟影响。
 * Callback context:
 * - SOFTIRQ runs inline in timer IRQ bottom-half with IRQs masked; keep it short/non-blocking.
 * - THREAD runs on the timer service thread; blocking is allowed but scheduling latency applies.
 */
enum soft_timer_context {
    SOFT_TIMER_CTX_SOFTIRQ = 0,
    SOFT_TIMER_CTX_THREAD = 1,
    SOFT_TIMER_CTX_NONE = 2,
};

typedef void (*soft_timer_cb_t)(void *arg);

/*
 * 初始化定时器池、job 环和 timer service 线程，返回服务线程 id（失败返回 -1）。
 * 仅可在创建内核线程前调用一次；延迟与周期单位为系统 tick（当前 100 Hz）。
 * Initialize timer pool, job ring, and timer service thread; returns service thread id or -1.
 * Call once before starting kernel threads; delay/period are in system ticks (currently 100 Hz).
 */
int soft_timer_init(uint8_t service_priority);
/* 创建未激活的软件定时器，返回定时器 id（失败返回 SOFT_TIMER_ID_INVALID）。
 * Create an inactive soft timer and return its id (or SOFT_TIMER_ID_INVALID). */
int soft_timer_create(const char *name, soft_timer_cb_t callback, void *arg,
                      enum soft_timer_context context);
/*
 * 启动或重启定时器；delay_ticks 必须大于 0，period_ticks 为 0 表示单次触发。
 * 重启与停止都会递增 generation，使已排队的旧线程回调被丢弃。
 * Start/restart a timer; delay_ticks must be > 0, period_ticks == 0 means one-shot.
 * Start/stop bump generation so stale queued thread callbacks are discarded.
 */
bool soft_timer_start(int id, uint32_t delay_ticks, uint32_t period_ticks);
bool soft_timer_stop(int id);
/* 修改周期；若定时器处于激活态且新周期 > 0，则从当前 tick 重新装载下一次到期。
 * Change period; if active and new period > 0, re-arm next expiry from the current tick. */
bool soft_timer_set_period(int id, uint32_t period_ticks);
/*
 * 每 tick 调用一次，且应位于定时器 IRQ 的 gic_eoi() 之后、thread_tick() 之前。
 * 按 deadline 升序触发（同 deadline FIFO）：softirq 回调就地执行，thread 回调进入
 * 16 项有界 job 环并唤醒服务线程；周期定时器从当前 tick 重新装载，不补发错过的周期。
 * Call once per tick after timer IRQ gic_eoi() and before thread_tick(). Fires sorted
 * deadlines (FIFO on ties): softirq callbacks run inline, thread callbacks enter a bounded
 * 16-entry job ring; periodic timers re-arm from now without catch-up bursts.
 */
void soft_timer_tick(uint64_t now);
/* 返回当前正在执行的回调上下文；仅在回调内读取有意义。 / Meaningful only inside callbacks. */
enum soft_timer_context soft_timer_callback_context(void);
/* 打印定时器、服务线程与 job 环统计。 / Print timers, service thread, and job-ring stats. */
void soft_timer_diag_print(void);

/*
 * QEMU 边界：QEMU 仅验证 Tick 级逻辑、顺序与超时精度；微秒/亚毫秒抖动与真实中断
 * 延迟需在真机上结合硬件定时器实测。
 * QEMU boundary: QEMU verifies tick-level logic, ordering, and timeout precision only;
 * sub-tick jitter and real IRQ latency require hardware timer measurements on real silicon.
 */

#endif
