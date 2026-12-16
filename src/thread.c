#include <stddef.h>
#include <stdint.h>

#include "kprintf.h"
#include "thread.h"
#include "timer.h"

extern void context_switch(uint64_t **old_sp, uint64_t *new_sp);
extern void thread_trampoline(void);

static struct thread threads[MAX_THREADS] __attribute__((aligned(16)));
static struct thread *current;
static int current_index = -1;
static uint64_t next_thread_id;
static uint64_t *bootstrap_sp;

static int index_of(const struct thread *t)
{
    return (int)(t - threads);
}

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

static struct thread *find_next_ready(void)
{
    int start = (current_index < 0) ? 0 : current_index + 1;

    for (int n = 0; n < MAX_THREADS; n++) {
        int idx = (start + n) % MAX_THREADS;
        if (threads[idx].used && threads[idx].state == THREAD_READY) {
            return &threads[idx];
        }
    }
    return NULL;
}

void thread_init(void)
{
    for (int i = 0; i < MAX_THREADS; i++) {
        threads[i].sp = NULL;
        threads[i].name = NULL;
        threads[i].entry = NULL;
        threads[i].id = 0;
        threads[i].state = THREAD_UNUSED;
        threads[i].used = 0;
    }
    current = NULL;
    current_index = -1;
    next_thread_id = 1;
}

int thread_create(const char *name, thread_entry_t entry)
{
    if (entry == NULL) {
        return -1;
    }

    for (int i = 0; i < MAX_THREADS; i++) {
        if (threads[i].used) {
            continue;
        }

        threads[i].name = name;
        threads[i].entry = entry;
        threads[i].id = next_thread_id++;
        threads[i].state = THREAD_READY;
        threads[i].used = 1;
        build_initial_context(&threads[i]);

        uint64_t stack_bottom = (uint64_t)(uintptr_t)threads[i].stack;
        uint64_t stack_top = (uint64_t)(uintptr_t)(threads[i].stack + THREAD_STACK_WORDS);
        kprintf("[thread] %s: stack 0x%llx - 0x%llx, initial sp=%p\n",
                name,
                (unsigned long long)stack_bottom,
                (unsigned long long)stack_top,
                (void *)threads[i].sp);

        return (int)threads[i].id;
    }

    return -1;
}

void thread_start(void)
{
    struct thread *next = find_next_ready();

    if (next == NULL) {
        kprintf("[thread] no runnable thread\n");
        for (;;) {
            __asm__ volatile("wfi");
        }
    }

    current = next;
    current_index = index_of(next);
    next->state = THREAD_RUNNING;

    context_switch(&bootstrap_sp, next->sp);

    for (;;) {
        __asm__ volatile("wfi");
    }
}

void thread_yield(void)
{
    struct thread *prev = current;
    if (prev == NULL) {
        return;
    }

    struct thread *next = find_next_ready();
    if (next == NULL) {
        return;
    }

    prev->state = THREAD_READY;
    next->state = THREAD_RUNNING;
    current = next;
    current_index = index_of(next);

    context_switch(&prev->sp, next->sp);
}

/*
 * 定时器抢占调度点，由 irq_dispatch() 在 gic_eoi() 之后调用。
 *
 * 100 Hz 下每 25 tick（250 ms）做一次 RR 决策：当前 RUNNING -> READY，按 TCB
 * 顺序选下一个 READY -> RUNNING。被切出的线程保存的是 IRQ 嵌套上下文；恢复后
 * 会继续完成 irq_entry 的现场恢复并 eret 回被中断代码。扫描最多 MAX_THREADS
 * 个 TCB，开销有界；无其他 READY 线程时不切换。
 */
void thread_tick(void)
{
    struct thread *prev = current;

    if (prev == NULL) {
        return;
    }
    if ((timer_get_ticks() % THREAD_TIMESLICE_TICKS) != 0) {
        return;
    }

    struct thread *next = find_next_ready();
    if (next == NULL) {
        return;
    }

    prev->state = THREAD_READY;
    next->state = THREAD_RUNNING;
    current = next;
    current_index = index_of(next);

    context_switch(&prev->sp, next->sp);
}

void thread_exit(void)
{
    struct thread *prev = current;

    if (prev != NULL) {
        prev->state = THREAD_UNUSED;
        prev->used = 0;
    }

    struct thread *next = find_next_ready();
    if (next == NULL) {
        for (;;) {
            __asm__ volatile("wfi");
        }
    }

    current = next;
    current_index = index_of(next);
    next->state = THREAD_RUNNING;

    if (prev != NULL) {
        context_switch(&prev->sp, next->sp);
    }

    for (;;) {
        __asm__ volatile("wfi");
    }
}

struct thread *thread_current(void)
{
    return current;
}
