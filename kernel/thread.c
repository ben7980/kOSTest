#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/context.h"
#include "arch/cpu.h"
#include "arch/irq.h"
#include "arch/spinlock.h"
#include "bsp/timer.h"
#include "kernel/kprintf.h"
#include "kernel/thread.h"

static struct thread threads[MAX_THREADS] __attribute__((aligned(16)));
static struct spinlock sched_lock = SPINLOCK_INITIALIZER;
static uint64_t next_thread_id;
static struct thread *delay_head;
static uint64_t stack_fault_count;

static inline struct cpu_local *sched_cpu(void)
{
    return arch_cpu_local();
}

static inline struct thread *current_get(void)
{
    struct cpu_local *cpu = sched_cpu();
    return cpu != NULL ? cpu->current : NULL;
}

static inline bool need_resched_get(void)
{
    struct cpu_local *cpu = sched_cpu();
    return cpu != NULL && cpu->need_resched != 0U;
}

static inline void need_resched_set(bool value)
{
    struct cpu_local *cpu = sched_cpu();
    if (cpu != NULL) {
        cpu->need_resched = value ? 1U : 0U;
    }
}

static void delay_insert(struct thread *t);
static void delay_remove(struct thread *t);

static void thread_idle_entry(void)
{
    for (;;) {
        arch_wfi();
    }
}

/* 每个优先级一条环形就绪队列；bitmap 的最低置位即最高优先级。 */
static struct thread *ready_queues[THREAD_PRIORITY_LEVELS][MAX_THREADS];
static uint8_t ready_head[THREAD_PRIORITY_LEVELS];
static uint8_t ready_tail[THREAD_PRIORITY_LEVELS];
static uint8_t ready_count[THREAD_PRIORITY_LEVELS];
static uint32_t ready_bitmap;

static void build_initial_context(struct thread *t)
{
    uint64_t *sp = (uint64_t *)((uintptr_t)(t->stack + THREAD_STACK_WORDS) & ~0xFUL);

    sp -= 12;
    for (int i = 0; i < 12; i++) {
        sp[i] = 0;
    }

    sp[0] = (uint64_t)t->entry;
    sp[11] = (uint64_t)thread_trampoline;
    t->sp = sp;
}

bool thread_blocking_allowed(const char *name)
{
    if (arch_irq_nest() != 0 || !arch_irq_enabled()) {
        kprintf("[irq] ERROR: %s called with IRQ disabled (nest=%u)\n",
                name, (unsigned)arch_irq_nest());
        return false;
    }
    return true;
}

static void ready_enqueue(struct thread *t)
{
    uint8_t priority = t->priority;
    uint8_t tail = ready_tail[priority];

    ready_queues[priority][tail] = t;
    ready_tail[priority] = (uint8_t)((tail + 1U) % MAX_THREADS);
    ready_count[priority]++;
    ready_bitmap |= 1U << priority;
    t->state = THREAD_READY;

    if (current_get() != NULL && t != current_get() && t->priority < current_get()->priority) {
        need_resched_set(true);
    }
}

static void ready_remove(struct thread *t)
{
    uint8_t priority = t->priority;
    uint8_t count = ready_count[priority];

    for (uint8_t n = 0; n < count; n++) {
        uint8_t idx = (uint8_t)((ready_head[priority] + n) % MAX_THREADS);
        if (ready_queues[priority][idx] != t) {
            continue;
        }

        uint8_t tail = ready_tail[priority];
        uint8_t cur = idx;
        while ((uint8_t)((cur + 1U) % MAX_THREADS) != tail) {
            uint8_t next = (uint8_t)((cur + 1U) % MAX_THREADS);
            ready_queues[priority][cur] = ready_queues[priority][next];
            cur = next;
        }
        ready_tail[priority] = (uint8_t)((tail + MAX_THREADS - 1U) % MAX_THREADS);
        ready_queues[priority][ready_tail[priority]] = NULL;
        ready_count[priority] = (uint8_t)(count - 1U);
        if (ready_count[priority] == 0) {
            ready_head[priority] = 0;
            ready_tail[priority] = 0;
            ready_bitmap &= ~(1U << priority);
        }
        return;
    }
}

static struct thread *ready_dequeue_highest(void)
{
    if (ready_bitmap == 0) {
        return NULL;
    }

    uint32_t priority = (uint32_t)__builtin_ctz(ready_bitmap);
    struct thread *t = ready_queues[priority][ready_head[priority]];

    ready_head[priority] = (uint8_t)((ready_head[priority] + 1U) % MAX_THREADS);
    ready_count[priority]--;
    if (ready_count[priority] == 0) {
        ready_bitmap &= ~(1U << priority);
    }
    return t;
}

static void stack_prepare(struct thread *t)
{
    for (uint32_t i = 0; i < THREAD_STACK_WORDS; i++) {
        t->stack[i] = THREAD_STACK_FILL_PATTERN;
    }
    t->stack[0] = THREAD_STACK_CANARY_LOW;
    t->stack[1] = THREAD_STACK_CANARY_HIGH;
}

static bool stack_canary_ok(const struct thread *t)
{
    return t->stack[0] == THREAD_STACK_CANARY_LOW &&
           t->stack[1] == THREAD_STACK_CANARY_HIGH;
}

static uint32_t stack_measure_used(const struct thread *t)
{
    const uint64_t *p = t->stack + THREAD_STACK_GUARD_WORDS;
    const uint64_t *end = t->stack + THREAD_STACK_WORDS;

    while (p < end && *p == THREAD_STACK_FILL_PATTERN) {
        p++;
    }
    if (p == end) {
        return 0;
    }

    uint64_t bytes = (uint64_t)((uintptr_t)end - (uintptr_t)p);
    return bytes > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)bytes;
}

static uintptr_t stack_pointer_now(void)
{
    uintptr_t sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    return sp;
}

/*
 * Validate canary and SP bounds before re-enqueueing current. A failed thread
 * becomes THREAD_FAULTED and is never scheduled again.
 * 重新入队当前线程前校验 canary 与 SP 范围；失败线程标记为 THREAD_FAULTED 且不再调度。
 */
static bool stack_guard_ok_current_locked(const char *where)
{
    struct thread *t = current_get();

    if (t == NULL || !t->used) {
        return true;
    }
    if (t->state == THREAD_FAULTED) {
        return false;
    }

    uintptr_t sp = stack_pointer_now();
    uintptr_t low = (uintptr_t)(t->stack + THREAD_STACK_GUARD_WORDS);
    uintptr_t high = (uintptr_t)(t->stack + THREAD_STACK_WORDS);
    bool canary_ok = stack_canary_ok(t);
    bool sp_ok = sp >= low && sp <= high;

    if (canary_ok && sp_ok) {
        uint64_t used = (uint64_t)(high - sp);
        if (used > t->stack_peak) {
            t->stack_peak = used > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)used;
        }
        return true;
    }

    if (t->state == THREAD_READY) {
        ready_remove(t);
    } else if (t->state == THREAD_BLOCKED) {
        delay_remove(t);
    }
    t->state = THREAD_FAULTED;
    stack_fault_count++;
    kprintf("[stack] WARNING: %s check failed for %s(id=%llu): canary=%s sp_range=%s sp=0x%llx [0x%llx,0x%llx); isolated as FAULTED\n",
            where,
            t->name != NULL ? t->name : "?",
            (unsigned long long)t->id,
            canary_ok ? "OK" : "BAD",
            sp_ok ? "OK" : "BAD",
            (unsigned long long)sp,
            (unsigned long long)low,
            (unsigned long long)high);
    return false;
}

/*
 * 切换前把当前上下文的中断嵌套层数保存到 TCB，再把下一个线程的层数装入
 * 当前 CPU 计数。这样协作式 yield 在 guard 内切出、稍后恢复时，仍能按原
 * token 准确执行最后一次 irq_restore()。
 */
/*
 * 调用者必须持有 sched_lock 且本核 IRQ 关闭；切换到 next 前释放锁，避免
 * 新线程在同核 IRQ 中或从核快照时与我们持有的锁互相等待。
 * Caller holds sched_lock with local IRQs disabled; unlock before switching so
 * the next thread and secondary snapshots never block on a lock held across switch.
 */
static void switch_to(struct thread *prev, struct thread *next)
{
    struct cpu_local *cpu = sched_cpu();

    if (prev != NULL) {
        prev->irq_nest = arch_irq_nest();
    }
    arch_irq_nest_set(next->irq_nest);
    cpu->current = next;
    next->run_count++;
    spin_unlock(&sched_lock);
    context_switch(prev != NULL ? &prev->sp : &cpu->bootstrap_sp, next->sp);
}

bool thread_need_resched(void)
{
    return need_resched_get();
}

void thread_wake_locked(struct thread *t)
{
    if (t == NULL) {
        return;
    }
    irq_state_t state = spin_lock_irqsave(&sched_lock);
    delay_remove(t);
    if (t->state == THREAD_BLOCKED) {
        t->wait_next = NULL;
        ready_enqueue(t);
    }
    spin_unlock_irqrestore(&sched_lock, state);
}

bool thread_block_current_locked(void)
{
    return thread_block_current_locked_timed(0);
}

bool thread_block_current_locked_timed(uint32_t timeout_ticks)
{
    spin_lock(&sched_lock);
    struct cpu_local *cpu = sched_cpu();
    struct thread *prev = cpu != NULL ? cpu->current : NULL;

    if (prev == NULL) {
        spin_unlock(&sched_lock);
        return false;
    }

    prev->state = THREAD_BLOCKED;
    if (timeout_ticks > 0) {
        prev->wake_tick = timer_get_ticks() + timeout_ticks;
        delay_insert(prev);
    }

    struct thread *next = ready_dequeue_highest();
    if (next == NULL) {
        if (timeout_ticks > 0) {
            delay_remove(prev);
        }
        prev->state = THREAD_RUNNING;
        spin_unlock(&sched_lock);
        return false;
    }

    next->state = THREAD_RUNNING;
    need_resched_set(false);
    switch_to(prev, next);
    return true;
}

void thread_set_priority_locked(struct thread *t, uint8_t priority)
{
    if (t == NULL) {
        return;
    }

    irq_state_t state = spin_lock_irqsave(&sched_lock);
    if (!t->used || priority >= THREAD_PRIORITY_LEVELS ||
        t->priority == priority) {
        spin_unlock_irqrestore(&sched_lock, state);
        return;
    }

    if (t->state == THREAD_READY) {
        ready_remove(t);
        t->priority = priority;
        ready_enqueue(t);
        spin_unlock_irqrestore(&sched_lock, state);
        return;
    }

    t->priority = priority;
    if (t == current_get() && priority > 0) {
        uint32_t higher_ready = ready_bitmap & ((1U << priority) - 1U);
        if (higher_ready != 0) {
            need_resched_set(true);
        }
    }
    spin_unlock_irqrestore(&sched_lock, state);
}

static void delay_insert(struct thread *t)
{
    struct thread **link = &delay_head;

    while (*link != NULL && (*link)->wake_tick <= t->wake_tick) {
        link = &(*link)->delay_next;
    }

    t->delay_next = *link;
    *link = t;
}

static void delay_remove(struct thread *t)
{
    struct thread **link = &delay_head;

    while (*link != NULL && *link != t) {
        link = &(*link)->delay_next;
    }
    if (*link == t) {
        *link = t->delay_next;
    }
    t->delay_next = NULL;
}

static bool wake_expired(uint64_t now)
{
    bool woke = false;

    while (delay_head != NULL && delay_head->wake_tick <= now) {
        struct thread *t = delay_head;

        delay_head = t->delay_next;
        t->delay_next = NULL;

        if (t->used && t->state == THREAD_BLOCKED) {
            ready_enqueue(t);
            woke = true;
        }
    }

    return woke;
}

void thread_init(void)
{
    spin_lock_init(&sched_lock);
    struct cpu_local *cpu = sched_cpu();
    if (cpu != NULL) {
        cpu->current = NULL;
        cpu->bootstrap_sp = NULL;
        cpu->need_resched = 0U;
        cpu->irq_nest = 0U;
    }

    for (int i = 0; i < MAX_THREADS; i++) {
        threads[i].sp = NULL;
        threads[i].name = NULL;
        threads[i].entry = NULL;
        threads[i].id = 0;
        threads[i].wake_tick = 0;
        threads[i].base_priority = THREAD_PRIORITY_DEFAULT;
        threads[i].priority = THREAD_PRIORITY_DEFAULT;
        threads[i].irq_nest = 0;
        threads[i].state = THREAD_UNUSED;
        threads[i].used = 0;
        threads[i].run_count = 0;
        threads[i].tick_count = 0;
        threads[i].stack_peak = 0;
        threads[i].delay_next = NULL;
        threads[i].wait_next = NULL;
    }

    for (int priority = 0; priority < THREAD_PRIORITY_LEVELS; priority++) {
        ready_head[priority] = 0;
        ready_tail[priority] = 0;
        ready_count[priority] = 0;
        for (int i = 0; i < MAX_THREADS; i++) {
            ready_queues[priority][i] = NULL;
        }
    }

    next_thread_id = 1;
    delay_head = NULL;
    stack_fault_count = 0;
    ready_bitmap = 0;

    struct thread *idle = &threads[0];
    idle->name = "idle";
    idle->entry = thread_idle_entry;
    idle->id = next_thread_id++;
    idle->base_priority = THREAD_PRIORITY_LOWEST;
    idle->priority = THREAD_PRIORITY_LOWEST;
    idle->state = THREAD_READY;
    idle->used = 1;
    stack_prepare(idle);
    build_initial_context(idle);
    ready_enqueue(idle);
}

int thread_create_with_priority(const char *name, thread_entry_t entry, uint8_t priority)
{
    if (entry == NULL || priority >= THREAD_PRIORITY_LEVELS) {
        return -1;
    }

    bool can_preempt = arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    spin_lock(&sched_lock);
    struct thread *t = NULL;

    for (int i = 0; i < MAX_THREADS; i++) {
        if (!threads[i].used) {
            t = &threads[i];
            break;
        }
    }

    if (t == NULL) {
        spin_unlock(&sched_lock);
        irq_restore(state);
        return -1;
    }

    t->name = name;
    t->entry = entry;
    t->id = next_thread_id++;
    t->wake_tick = 0;
    t->base_priority = priority;
    t->priority = priority;
    t->irq_nest = 0;
    t->state = THREAD_READY;
    t->used = 1;
    t->run_count = 0;
    t->tick_count = 0;
    t->stack_peak = 0;
    t->delay_next = NULL;
    t->wait_next = NULL;
    stack_prepare(t);
    build_initial_context(t);
    ready_enqueue(t);

    struct thread *cur = current_get();
    bool preempt = cur != NULL && priority < cur->priority;
    uint64_t id = t->id;
    uint64_t stack_bottom = (uint64_t)(uintptr_t)t->stack;
    uint64_t stack_top = (uint64_t)(uintptr_t)(t->stack + THREAD_STACK_WORDS);
    uint64_t initial_sp = (uint64_t)(uintptr_t)t->sp;
    spin_unlock(&sched_lock);
    irq_restore(state);

    kprintf("[thread] %s: priority=%u, stack 0x%llx - 0x%llx, initial sp=0x%llx\n",
            name,
            (unsigned)priority,
            (unsigned long long)stack_bottom,
            (unsigned long long)stack_top,
            (unsigned long long)initial_sp);

    if (can_preempt && preempt) {
        thread_yield();
    }

    return (int)id;
}

int thread_create(const char *name, thread_entry_t entry)
{
    return thread_create_with_priority(name, entry, THREAD_PRIORITY_DEFAULT);
}

void thread_start(void)
{
    arch_irq_disable();
    spin_lock(&sched_lock);
    struct thread *next = ready_dequeue_highest();

    if (next == NULL) {
        spin_unlock(&sched_lock);
        arch_irq_enable();
        kprintf("[thread] no runnable thread\n");
        for (;;) {
            arch_wfi();
        }
    }

    next->state = THREAD_RUNNING;
    need_resched_set(false);
    switch_to(NULL, next);

    for (;;) {
        arch_wfi();
    }
}

static void __attribute__((noreturn)) halt_no_runnable(const struct thread *faulted)
{
    kprintf("[stack] no runnable thread after isolating %s; system halted\n",
            faulted != NULL && faulted->name != NULL ? faulted->name : "?");
    arch_irq_disable();
    for (;;) {
        arch_wfi();
    }
}

void thread_yield(void)
{
    if (!thread_blocking_allowed("thread_yield")) {
        return;
    }

    irq_state_t state = irq_save();
    spin_lock(&sched_lock);
    struct thread *prev = current_get();

    if (prev == NULL) {
        spin_unlock(&sched_lock);
        irq_restore(state);
        return;
    }

    bool prev_ok = stack_guard_ok_current_locked("yield");
    if (!prev_ok) {
        struct thread *next = ready_dequeue_highest();
        if (next == NULL) {
            spin_unlock(&sched_lock);
            halt_no_runnable(prev);
        }
        next->state = THREAD_RUNNING;
        need_resched_set(false);
        switch_to(prev, next);
        irq_restore(state);
        return;
    }

    ready_enqueue(prev);
    struct thread *next = ready_dequeue_highest();
    if (next == NULL || next == prev) {
        prev->state = THREAD_RUNNING;
        need_resched_set(false);
        spin_unlock(&sched_lock);
        irq_restore(state);
        return;
    }

    next->state = THREAD_RUNNING;
    need_resched_set(false);
    switch_to(prev, next);
    irq_restore(state);
}

static void reschedule_current_locked(void)
{
    struct thread *prev = current_get();
    if (prev == NULL) {
        need_resched_set(false);
        spin_unlock(&sched_lock);
        return;
    }

    bool prev_ok = stack_guard_ok_current_locked("reschedule");
    if (prev_ok) {
        ready_enqueue(prev);
    }

    struct thread *next = ready_dequeue_highest();
    if (next == NULL) {
        if (!prev_ok) {
            spin_unlock(&sched_lock);
            halt_no_runnable(prev);
        }
        prev->state = THREAD_RUNNING;
        need_resched_set(false);
        spin_unlock(&sched_lock);
        return;
    }
    if (next == prev) {
        prev->state = THREAD_RUNNING;
        need_resched_set(false);
        spin_unlock(&sched_lock);
        return;
    }

    next->state = THREAD_RUNNING;
    need_resched_set(false);

    if (next->priority < prev->priority) {
        kprintf("[sched] preempt: %s(p=%u) -> %s(p=%u) at tick=%llu\n",
                prev->name, (unsigned)prev->priority,
                next->name, (unsigned)next->priority,
                (unsigned long long)timer_get_ticks());
    }

    switch_to(prev, next);
}

/*
 * 定时器调度点，由 irq_dispatch() 在 gic_eoi() 之后调用。
 * Timer scheduling point called by irq_dispatch() after gic_eoi().
 *
 * 每个 tick 先唤醒到期阻塞线程；ready_enqueue() 会把比当前线程更高优先级
 * 的线程标记为 need_resched。只有需要抢占或同优先级时间片到期时才入队当前
 * 线程并选择最高优先级 READY 线程，避免低优先级线程抢占高优先级线程。
 * Each tick wakes expired blockers; ready_enqueue() marks need_resched for a
 * higher-priority thread. Only a preemption request or same-priority timeslice
 * expiry requeues the current thread and selects the highest-priority READY thread.
 */
void thread_tick(void)
{
    uint64_t now = timer_get_ticks();

    spin_lock(&sched_lock);
    (void)wake_expired(now);

    struct cpu_local *cpu = sched_cpu();
    if (cpu == NULL || cpu->current == NULL) {
        spin_unlock(&sched_lock);
        return;
    }
    cpu->current->tick_count++;
    if (!stack_guard_ok_current_locked("tick")) {
        reschedule_current_locked();
        return;
    }
    if (!need_resched_get() && (now % THREAD_TIMESLICE_TICKS) != 0) {
        spin_unlock(&sched_lock);
        return;
    }

    reschedule_current_locked();
}

/*
 * UART 等非定时器 IRQ 的退出调度点：只有 ISR 唤醒更高优先级任务时才切出。
 * Post-EOI scheduling point for non-timer IRQs such as UART; switch only when
 * the ISR woke a higher-priority task or requested rescheduling.
 */
void thread_irq_preempt(void)
{
    spin_lock(&sched_lock);
    if (current_get() == NULL || !need_resched_get()) {
        spin_unlock(&sched_lock);
        return;
    }
    reschedule_current_locked();
}

void os_delay(uint64_t ticks)
{
    if (!thread_blocking_allowed("os_delay")) {
        return;
    }
    if (ticks == 0) {
        thread_yield();
        return;
    }

    irq_state_t state = irq_save();
    spin_lock(&sched_lock);
    struct thread *prev = current_get();

    if (prev == NULL) {
        spin_unlock(&sched_lock);
        irq_restore(state);
        return;
    }

    struct thread *next = ready_dequeue_highest();
    if (next == NULL) {
        spin_unlock(&sched_lock);
        irq_restore(state);
        return;
    }

    prev->wake_tick = timer_get_ticks() + ticks;
    prev->state = THREAD_BLOCKED;
    delay_insert(prev);

    next->state = THREAD_RUNNING;
    need_resched_set(false);
    switch_to(prev, next);
    irq_restore(state);
}

void os_sleep(uint64_t ticks)
{
    os_delay(ticks);
}

void thread_exit(void)
{
    if (!thread_blocking_allowed("thread_exit")) {
        for (;;) {
            arch_wfi();
        }
    }

    irq_state_t state = irq_save();
    spin_lock(&sched_lock);
    struct thread *prev = current_get();

    if (prev != NULL) {
        if (prev->state == THREAD_BLOCKED) {
            delay_remove(prev);
        }
        prev->state = THREAD_UNUSED;
        prev->used = 0;
    }

    struct thread *next = ready_dequeue_highest();
    if (next == NULL) {
        struct cpu_local *cpu = sched_cpu();
        if (cpu != NULL) {
            cpu->current = NULL;
        }
        need_resched_set(false);
        spin_unlock(&sched_lock);
        irq_restore(state);
        for (;;) {
            arch_wfi();
        }
    }

    next->state = THREAD_RUNNING;
    need_resched_set(false);
    switch_to(prev, next);

    irq_restore(state);
    for (;;) {
        arch_wfi();
    }
}

struct thread *thread_current(void)
{
    return current_get();
}

static const char *thread_state_name(enum thread_state state)
{
    switch (state) {
    case THREAD_READY:
        return "READY";
    case THREAD_RUNNING:
        return "RUNNING";
    case THREAD_BLOCKED:
        return "BLOCKED";
    case THREAD_FAULTED:
        return "FAULTED";
    case THREAD_UNUSED:
    default:
        return "UNUSED";
    }
}

int thread_snapshot(struct thread_info *out, int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }

    irq_state_t state = irq_save();
    spin_lock(&sched_lock);
    int count = 0;
    for (int i = 0; i < MAX_THREADS && count < max; i++) {
        if (!threads[i].used) {
            continue;
        }
        uint32_t used = stack_measure_used(&threads[i]);
        if (used > threads[i].stack_peak) {
            threads[i].stack_peak = used;
        }
        out[count].name = threads[i].name;
        out[count].id = threads[i].id;
        out[count].priority = threads[i].priority;
        out[count].base_priority = threads[i].base_priority;
        out[count].state = threads[i].state;
        out[count].run_count = threads[i].run_count;
        out[count].tick_count = threads[i].tick_count;
        out[count].stack_used = used;
        out[count].stack_peak = threads[i].stack_peak;
        out[count].canary_ok = stack_canary_ok(&threads[i]);
        count++;
    }
    spin_unlock(&sched_lock);
    irq_restore(state);
    return count;
}

void thread_stack_corrupt_canary(void)
{
    irq_state_t state = irq_save();
    spin_lock(&sched_lock);
    struct thread *t = current_get();
    if (t != NULL && t->used) {
        t->stack[0] ^= 0x1ULL;
    }
    spin_unlock(&sched_lock);
    irq_restore(state);
}

void thread_diag_print(void)
{
    struct thread_info infos[MAX_THREADS];
    int count = thread_snapshot(infos, MAX_THREADS);

    irq_state_t state = spin_lock_irqsave(&sched_lock);
    uint64_t faults = stack_fault_count;
    spin_unlock_irqrestore(&sched_lock, state);

    kprintf("[diag] stack faults=%llu usable=%lu B guard=%u B\n",
            (unsigned long long)faults,
            (unsigned long)THREAD_STACK_USABLE_BYTES,
            (unsigned)THREAD_STACK_GUARD_BYTES);
    kprintf("ID NAME       STATE   PRI BASE RUNS TICKS  USED  PEAK CANARY\n");
    for (int i = 0; i < count; i++) {
        kprintf("%-2llu %-10s %-7s %3u %4u %4llu %5llu %5u %5u %s\n",
                (unsigned long long)infos[i].id,
                infos[i].name,
                thread_state_name(infos[i].state),
                (unsigned)infos[i].priority,
                (unsigned)infos[i].base_priority,
                (unsigned long long)infos[i].run_count,
                (unsigned long long)infos[i].tick_count,
                (unsigned)infos[i].stack_used,
                (unsigned)infos[i].stack_peak,
                infos[i].canary_ok ? "OK" : "BAD");
    }
}
