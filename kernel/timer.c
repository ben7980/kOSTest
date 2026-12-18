#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/cpu.h"
#include "arch/irq.h"
#include "arch/spinlock.h"
#include "bsp/timer.h"
#include "kernel/kprintf.h"
#include "kernel/sync.h"
#include "kernel/thread.h"
#include "kernel/timer.h"

#define SOFT_TIMER_JOB_CAPACITY 16U

struct soft_timer {
    bool used;
    bool active;
    uint32_t id;
    const char *name;
    soft_timer_cb_t callback;
    void *arg;
    enum soft_timer_context context;
    uint64_t deadline;
    uint32_t period_ticks;
    uint32_t generation;
    uint64_t expired_count;
    struct soft_timer *next;
};

struct soft_timer_job {
    int timer_id;
    uint32_t generation;
    soft_timer_cb_t callback;
    void *arg;
};

struct soft_timer_diag_row {
    uint32_t id;
    const char *name;
    enum soft_timer_context context;
    bool active;
    uint32_t period_ticks;
    uint64_t deadline;
    uint64_t expired_count;
};

static struct soft_timer timers[MAX_SOFT_TIMERS];
static struct soft_timer *active_head;
static int next_timer_id = 1;
static struct soft_timer_job jobs[SOFT_TIMER_JOB_CAPACITY];
static uint32_t job_head;
static uint32_t job_tail;
static uint32_t job_count;
static struct semaphore service_sem;
static struct spinlock timer_lock = SPINLOCK_INITIALIZER;
static int service_thread_id = SOFT_TIMER_ID_INVALID;
static bool initialized;
static uint64_t expired_total;
static uint64_t callback_total;
static uint64_t dropped_jobs;
static uint64_t stale_jobs;

static uint8_t timer_context_get(void)
{
    struct cpu_local *cpu = arch_cpu_local();
    return cpu != NULL ? (uint8_t)cpu->timer_context : (uint8_t)SOFT_TIMER_CTX_NONE;
}

static void timer_context_set(uint8_t context)
{
    struct cpu_local *cpu = arch_cpu_local();
    if (cpu != NULL) {
        cpu->timer_context = (uint32_t)context;
    }
}

static struct soft_timer *timer_find_locked(int id)
{
    for (uint32_t i = 0; i < MAX_SOFT_TIMERS; i++) {
        if (timers[i].used && (int)timers[i].id == id) {
            return &timers[i];
        }
    }
    return NULL;
}

/* 保持 active 链表按 deadline 升序；相同 deadline 插到已有节点之后，保证 FIFO。 */
static void active_insert_locked(struct soft_timer *t)
{
    struct soft_timer **link = &active_head;

    while (*link != NULL && (*link)->deadline <= t->deadline) {
        link = &(*link)->next;
    }
    t->next = *link;
    *link = t;
}

static void active_remove_locked(struct soft_timer *t)
{
    struct soft_timer **link = &active_head;

    while (*link != NULL && *link != t) {
        link = &(*link)->next;
    }
    if (*link == t) {
        *link = t->next;
    }
    t->next = NULL;
}

static bool job_pop_locked(struct soft_timer_job *out)
{
    if (job_count == 0) {
        return false;
    }

    *out = jobs[job_head];
    job_head = (job_head + 1U) % SOFT_TIMER_JOB_CAPACITY;
    job_count--;
    return true;
}

static bool job_push_locked(int timer_id, uint32_t generation,
                            soft_timer_cb_t callback, void *arg)
{
    if (job_count >= SOFT_TIMER_JOB_CAPACITY) {
        return false;
    }

    jobs[job_tail].timer_id = timer_id;
    jobs[job_tail].generation = generation;
    jobs[job_tail].callback = callback;
    jobs[job_tail].arg = arg;
    job_tail = (job_tail + 1U) % SOFT_TIMER_JOB_CAPACITY;
    job_count++;
    return true;
}

static bool job_generation_valid_locked(int timer_id, uint32_t generation)
{
    struct soft_timer *t = timer_find_locked(timer_id);

    return t != NULL && t->generation == generation;
}

static void soft_timer_service_thread(void)
{
    for (;;) {
        sem_wait(&service_sem);

        for (;;) {
            struct soft_timer_job job;
            uint8_t previous_context;
            irq_state_t state = spin_lock_irqsave(&timer_lock);

            if (!job_pop_locked(&job)) {
                spin_unlock_irqrestore(&timer_lock, state);
                break;
            }
            if (!job_generation_valid_locked(job.timer_id, job.generation)) {
                stale_jobs++;
                spin_unlock_irqrestore(&timer_lock, state);
                continue;
            }

            callback_total++;
            previous_context = timer_context_get();
            timer_context_set((uint8_t)SOFT_TIMER_CTX_THREAD);
            spin_unlock_irqrestore(&timer_lock, state);

            /* 服务线程上下文：允许回调阻塞；generation 检查避免执行已停止定时器。
             * Service-thread context allows blocking; generation check discards stopped timers. */
            job.callback(job.arg);

            state = spin_lock_irqsave(&timer_lock);
            timer_context_set(previous_context);
            spin_unlock_irqrestore(&timer_lock, state);
        }
    }
}

int soft_timer_init(uint8_t service_priority)
{
    if (initialized || service_priority >= THREAD_PRIORITY_LEVELS) {
        return SOFT_TIMER_ID_INVALID;
    }

    spin_lock_init(&timer_lock);

    for (uint32_t i = 0; i < MAX_SOFT_TIMERS; i++) {
        timers[i].used = false;
        timers[i].active = false;
        timers[i].id = 0;
        timers[i].name = NULL;
        timers[i].callback = NULL;
        timers[i].arg = NULL;
        timers[i].context = SOFT_TIMER_CTX_SOFTIRQ;
        timers[i].deadline = 0;
        timers[i].period_ticks = 0;
        timers[i].generation = 0;
        timers[i].expired_count = 0;
        timers[i].next = NULL;
    }
    for (uint32_t i = 0; i < SOFT_TIMER_JOB_CAPACITY; i++) {
        jobs[i].timer_id = SOFT_TIMER_ID_INVALID;
        jobs[i].generation = 0;
        jobs[i].callback = NULL;
        jobs[i].arg = NULL;
    }

    active_head = NULL;
    next_timer_id = 1;
    job_head = 0;
    job_tail = 0;
    job_count = 0;
    timer_context_set((uint8_t)SOFT_TIMER_CTX_NONE);
    expired_total = 0;
    callback_total = 0;
    dropped_jobs = 0;
    stale_jobs = 0;
    sem_init_binary(&service_sem, false);
    initialized = true;

    service_thread_id = thread_create_with_priority("timer", soft_timer_service_thread,
                                                    service_priority);
    if (service_thread_id < 0) {
        initialized = false;
    }
    return service_thread_id;
}

int soft_timer_create(const char *name, soft_timer_cb_t callback, void *arg,
                      enum soft_timer_context context)
{
    if (!initialized || callback == NULL ||
        (context != SOFT_TIMER_CTX_SOFTIRQ && context != SOFT_TIMER_CTX_THREAD)) {
        return SOFT_TIMER_ID_INVALID;
    }

    irq_state_t state = spin_lock_irqsave(&timer_lock);
    struct soft_timer *t = NULL;
    for (uint32_t i = 0; i < MAX_SOFT_TIMERS; i++) {
        if (!timers[i].used) {
            t = &timers[i];
            break;
        }
    }
    if (t == NULL) {
        spin_unlock_irqrestore(&timer_lock, state);
        return SOFT_TIMER_ID_INVALID;
    }

    t->used = true;
    t->active = false;
    t->id = (uint32_t)next_timer_id++;
    t->name = name != NULL ? name : "timer";
    t->callback = callback;
    t->arg = arg;
    t->context = context;
    t->deadline = 0;
    t->period_ticks = 0;
    t->generation = 0;
    t->expired_count = 0;
    t->next = NULL;
    int id = (int)t->id;
    spin_unlock_irqrestore(&timer_lock, state);
    return id;
}

bool soft_timer_start(int id, uint32_t delay_ticks, uint32_t period_ticks)
{
    if (!initialized || delay_ticks == 0) {
        return false;
    }

    irq_state_t state = spin_lock_irqsave(&timer_lock);
    struct soft_timer *t = timer_find_locked(id);
    if (t == NULL) {
        spin_unlock_irqrestore(&timer_lock, state);
        return false;
    }

    if (t->active) {
        active_remove_locked(t);
        t->active = false;
    }
    t->generation++;
    t->deadline = timer_get_ticks() + delay_ticks;
    t->period_ticks = period_ticks;
    t->active = true;
    active_insert_locked(t);
    spin_unlock_irqrestore(&timer_lock, state);
    return true;
}

bool soft_timer_stop(int id)
{
    if (!initialized) {
        return false;
    }

    irq_state_t state = spin_lock_irqsave(&timer_lock);
    struct soft_timer *t = timer_find_locked(id);
    if (t == NULL) {
        spin_unlock_irqrestore(&timer_lock, state);
        return false;
    }

    if (t->active) {
        active_remove_locked(t);
        t->active = false;
    }
    t->generation++;
    spin_unlock_irqrestore(&timer_lock, state);
    return true;
}

bool soft_timer_set_period(int id, uint32_t period_ticks)
{
    if (!initialized) {
        return false;
    }

    irq_state_t state = spin_lock_irqsave(&timer_lock);
    struct soft_timer *t = timer_find_locked(id);
    if (t == NULL) {
        spin_unlock_irqrestore(&timer_lock, state);
        return false;
    }

    t->period_ticks = period_ticks;
    if (t->active && period_ticks > 0) {
        active_remove_locked(t);
        t->deadline = timer_get_ticks() + period_ticks;
        active_insert_locked(t);
    }
    spin_unlock_irqrestore(&timer_lock, state);
    return true;
}

void soft_timer_tick(uint64_t now)
{
    if (!initialized) {
        return;
    }

    for (;;) {
        bool post_job = false;
        bool invoke_softirq = false;
        soft_timer_cb_t callback = NULL;
        void *arg = NULL;
        uint8_t previous_context = (uint8_t)SOFT_TIMER_CTX_NONE;
        irq_state_t state = irq_save();
        spin_lock(&timer_lock);
        struct soft_timer *t = active_head;

        if (t == NULL || t->deadline > now) {
            spin_unlock_irqrestore(&timer_lock, state);
            return;
        }

        active_head = t->next;
        t->next = NULL;
        t->active = false;
        t->expired_count++;
        expired_total++;

        callback = t->callback;
        arg = t->arg;
        enum soft_timer_context context = t->context;

        if (t->period_ticks > 0) {
            /* 周期从当前 tick 重新装载，不追赶错过的 tick。 / Re-arm from now, no catch-up. */
            t->deadline = now + t->period_ticks;
            t->active = true;
            active_insert_locked(t);
        }

        if (context == SOFT_TIMER_CTX_THREAD) {
            if (job_push_locked((int)t->id, t->generation, callback, arg)) {
                post_job = true;
            } else {
                dropped_jobs++;
            }
        } else {
            callback_total++;
            previous_context = timer_context_get();
            timer_context_set((uint8_t)SOFT_TIMER_CTX_SOFTIRQ);
            invoke_softirq = true;
        }
        spin_unlock(&timer_lock);

        if (post_job) {
            sem_post_from_isr(&service_sem);
        }
        if (invoke_softirq && callback != NULL) {
            /* 此时仍处于 IRQ 上下文且 IRQ 关闭。 / Still in IRQ context with IRQs masked. */
            callback(arg);
            timer_context_set(previous_context);
        }
        irq_restore(state);
    }
}

enum soft_timer_context soft_timer_callback_context(void)
{
    uint8_t context = timer_context_get();
    if (context == (uint8_t)SOFT_TIMER_CTX_SOFTIRQ ||
        context == (uint8_t)SOFT_TIMER_CTX_THREAD) {
        return (enum soft_timer_context)context;
    }
    return SOFT_TIMER_CTX_NONE;
}

static const char *timer_context_name(enum soft_timer_context context)
{
    return context == SOFT_TIMER_CTX_THREAD ? "thread" : "softirq";
}

void soft_timer_diag_print(void)
{
    struct soft_timer_diag_row rows[MAX_SOFT_TIMERS];
    uint32_t used = 0;
    uint32_t active = 0;
    uint32_t pending_jobs;
    int service_id;
    uint64_t expired;
    uint64_t callbacks;
    uint64_t dropped;
    uint64_t stale;

    irq_state_t state = spin_lock_irqsave(&timer_lock);
    for (uint32_t i = 0; i < MAX_SOFT_TIMERS; i++) {
        if (!timers[i].used) {
            continue;
        }
        rows[used].id = timers[i].id;
        rows[used].name = timers[i].name;
        rows[used].context = timers[i].context;
        rows[used].active = timers[i].active;
        rows[used].period_ticks = timers[i].period_ticks;
        rows[used].deadline = timers[i].deadline;
        rows[used].expired_count = timers[i].expired_count;
        used++;
        if (timers[i].active) {
            active++;
        }
    }
    pending_jobs = job_count;
    service_id = service_thread_id;
    expired = expired_total;
    callbacks = callback_total;
    dropped = dropped_jobs;
    stale = stale_jobs;
    spin_unlock_irqrestore(&timer_lock, state);

    kprintf("[timer] service_id=%d used=%u active=%u expired=%llu callbacks=%llu dropped_jobs=%llu stale_jobs=%llu pending_jobs=%u\n",
            service_id, (unsigned)used, (unsigned)active,
            (unsigned long long)expired, (unsigned long long)callbacks,
            (unsigned long long)dropped, (unsigned long long)stale,
            (unsigned)pending_jobs);
    kprintf("ID NAME       CTX     STATE  PERIOD DEADLINE  EXPIRED\n");
    for (uint32_t i = 0; i < used; i++) {
        kprintf("%-2u %-10s %-7s %-6s %6u %8llu %7llu\n",
                (unsigned)rows[i].id,
                rows[i].name != NULL ? rows[i].name : "?",
                timer_context_name(rows[i].context),
                rows[i].active ? "ACTIVE" : "STOP",
                (unsigned)rows[i].period_ticks,
                (unsigned long long)rows[i].deadline,
                (unsigned long long)rows[i].expired_count);
    }
}
