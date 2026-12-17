#ifndef MINI_OS_KERNEL_THREAD_H
#define MINI_OS_KERNEL_THREAD_H

#include <stdbool.h>
#include <stdint.h>

/* 4 TCBs: 1 built-in idle + up to 3 user threads. / 4 个 TCB：1 个内建 idle + 最多 3 个用户线程。 */
#define MAX_THREADS 4
#define MAX_USER_THREADS (MAX_THREADS - 1)
#define THREAD_PRIORITY_LEVELS 32
#define THREAD_PRIORITY_HIGHEST 0
#define THREAD_PRIORITY_LOWEST 31
#define THREAD_PRIORITY_DEFAULT 16
#define THREAD_STACK_SIZE 0x4000UL
#define THREAD_STACK_WORDS (THREAD_STACK_SIZE / sizeof(uint64_t))
/* 栈底保留 2 个字作为 canary；可用栈从 guard 之后到栈顶。
 * Reserve 2 bottom words as canary; usable stack spans from after the guard to top. */
#define THREAD_STACK_GUARD_WORDS 2U
#define THREAD_STACK_GUARD_BYTES (THREAD_STACK_GUARD_WORDS * 8U)
#define THREAD_STACK_USABLE_BYTES (THREAD_STACK_SIZE - THREAD_STACK_GUARD_BYTES)
#define THREAD_STACK_CANARY_LOW 0xC0DEC0DE5A5A5A5AULL
#define THREAD_STACK_CANARY_HIGH 0x5A5A5A5A0DDC0FFEULL
#define THREAD_STACK_FILL_PATTERN 0xA5A5A5A5A5A5A5A5ULL
/* 100 Hz 定时器下 25 tick = 250 ms 时间片 */
#define THREAD_TIMESLICE_TICKS 25

typedef void (*thread_entry_t)(void);

enum thread_state {
    THREAD_UNUSED = 0,
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_BLOCKED,
    THREAD_FAULTED,
};

struct thread {
    uint64_t *sp;
    uint64_t stack[THREAD_STACK_WORDS] __attribute__((aligned(16)));
    const char *name;
    thread_entry_t entry;
    uint64_t id;
    uint64_t wake_tick;
    uint8_t base_priority;
    uint8_t priority;
    uint32_t irq_nest;
    enum thread_state state;
    int used;
    uint64_t run_count;
    uint64_t tick_count;
    uint32_t stack_peak;
    struct thread *delay_next;
    struct thread *wait_next;
};

/* Snapshot record for ps and diagnostics. / 供 ps 与诊断使用的线程快照记录。 */
struct thread_info {
    const char *name;
    uint64_t id;
    uint8_t priority;
    uint8_t base_priority;
    enum thread_state state;
    uint64_t run_count;
    uint64_t tick_count;
    uint32_t stack_used;
    uint32_t stack_peak;
    bool canary_ok;
};

void thread_init(void);
int thread_create(const char *name, thread_entry_t entry);
int thread_create_with_priority(const char *name, thread_entry_t entry, uint8_t priority);
void thread_start(void) __attribute__((noreturn));
void thread_yield(void);
void thread_tick(void);
void thread_exit(void) __attribute__((noreturn));
void os_delay(uint64_t ticks);
void os_sleep(uint64_t ticks);

struct thread *thread_current(void);

/*
 * Thread-context guard and locked scheduler helpers used by sync primitives.
 * 线程上下文检查与供同步原语使用的关中断调度辅助接口。
 */
bool thread_blocking_allowed(const char *name);
bool thread_block_current_locked(void);
/* Block current with optional tick timeout (0 = forever); lock held. / 在持锁状态下阻塞当前线程，可选 tick 超时（0 为永久）。 */
bool thread_block_current_locked_timed(uint32_t timeout_ticks);
void thread_wake_locked(struct thread *t);
void thread_set_priority_locked(struct thread *t, uint8_t priority);
bool thread_need_resched(void);
/* Run scheduling check after IRQ EOI; IRQ context only. / 在 IRQ EOI 后执行调度检查，仅限 IRQ 上下文。 */
void thread_irq_preempt(void);
/* Copy used TCB metadata into caller buffer; returns count. / 将已使用 TCB 元数据复制到调用者缓冲区并返回数量。 */
int thread_snapshot(struct thread_info *out, int max);
/* Print per-thread scheduler counters, stack watermark, and canary state. / 打印各线程调度计数、栈水位与 canary 状态。 */
void thread_diag_print(void);
/* Selftest hook: corrupt the current thread's guard word. / 自检钩子：破坏当前线程的栈 guard 字。 */
void thread_stack_corrupt_canary(void);

#endif
