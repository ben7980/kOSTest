#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/irq.h"
#include "kernel/kprintf.h"
#include "kernel/sync.h"
#include "kernel/thread.h"

static void wait_push(struct thread **head, struct thread *t)
{
    t->wait_next = NULL;
    if (*head == NULL) {
        *head = t;
        return;
    }

    struct thread *tail = *head;
    while (tail->wait_next != NULL) {
        tail = tail->wait_next;
    }
    tail->wait_next = t;
}

static struct thread *wait_pop_highest(struct thread **head)
{
    if (*head == NULL) {
        return NULL;
    }

    struct thread *best = *head;
    struct thread **best_link = head;
    for (struct thread **link = head; *link != NULL; link = &(*link)->wait_next) {
        struct thread *t = *link;
        if (t->priority < best->priority) {
            best = t;
            best_link = link;
        }
    }

    *best_link = best->wait_next;
    best->wait_next = NULL;
    return best;
}

static void wait_remove(struct thread **head, struct thread *t)
{
    for (struct thread **link = head; *link != NULL; link = &(*link)->wait_next) {
        if (*link == t) {
            *link = t->wait_next;
            t->wait_next = NULL;
            return;
        }
    }
}

static void sem_post_locked(struct semaphore *sem)
{
    if (sem->count < sem->max_count) {
        sem->count++;
    }

    struct thread *waiter = wait_pop_highest(&sem->waiters);
    if (waiter != NULL) {
        thread_wake_locked(waiter);
    }
}

void sem_init(struct semaphore *sem, uint32_t initial_count)
{
    if (sem == NULL) {
        return;
    }
    sem->count = initial_count;
    sem->max_count = 0xFFFFFFFFU;
    sem->waiters = NULL;
}

void sem_init_binary(struct semaphore *sem, bool initially_available)
{
    if (sem == NULL) {
        return;
    }
    sem->count = initially_available ? 1U : 0U;
    sem->max_count = 1U;
    sem->waiters = NULL;
}

void sem_wait(struct semaphore *sem)
{
    if (sem == NULL || !thread_blocking_allowed("sem_wait")) {
        return;
    }

    irq_state_t state = irq_save();
    for (;;) {
        if (sem->count > 0) {
            sem->count--;
            irq_restore(state);
            return;
        }

        struct thread *self = thread_current();
        if (self == NULL) {
            irq_restore(state);
            return;
        }

        wait_push(&sem->waiters, self);
        if (!thread_block_current_locked()) {
            wait_remove(&sem->waiters, self);
            irq_restore(state);
            return;
        }
    }
}

void sem_post(struct semaphore *sem)
{
    if (sem == NULL || !thread_blocking_allowed("sem_post")) {
        return;
    }

    irq_state_t state = irq_save();
    sem_post_locked(sem);
    bool need = thread_need_resched();
    irq_restore(state);

    if (need && thread_need_resched()) {
        thread_yield();
    }
}

void sem_post_from_isr(struct semaphore *sem)
{
    if (sem == NULL) {
        return;
    }

    irq_state_t state = irq_save();
    sem_post_locked(sem);
    irq_restore(state);
}

void mutex_init(struct mutex *m)
{
    if (m == NULL) {
        return;
    }
    m->owner = NULL;
    m->waiters = NULL;
}

void mutex_lock(struct mutex *m)
{
    if (m == NULL || !thread_blocking_allowed("mutex_lock")) {
        return;
    }

    irq_state_t state = irq_save();
    struct thread *self = thread_current();
    if (self == NULL) {
        irq_restore(state);
        return;
    }

    for (;;) {
        if (m->owner == NULL) {
            m->owner = self;
            irq_restore(state);
            return;
        }

        if (m->owner == self) {
            irq_restore(state);
            kprintf("[mutex] ERROR: %s recursive lock rejected\n", self->name);
            return;
        }

        struct thread *owner = m->owner;
        wait_push(&m->waiters, self);

        /* Priority inheritance: owner inherits the highest waiter priority.
         * 优先级继承：持有者继承等待者中的最高优先级。 */
        if (self->priority < owner->priority) {
            uint8_t old_priority = owner->priority;
            thread_set_priority_locked(owner, self->priority);
            kprintf("[mutex] %s(p=%u) waits for %s(p=%u): inherit p=%u -> p=%u\n",
                    self->name, (unsigned)self->priority,
                    owner->name, (unsigned)old_priority,
                    (unsigned)old_priority, (unsigned)owner->priority);
        }

        if (!thread_block_current_locked()) {
            wait_remove(&m->waiters, self);
            irq_restore(state);
            return;
        }
    }
}

void mutex_unlock(struct mutex *m)
{
    if (m == NULL || !thread_blocking_allowed("mutex_unlock")) {
        return;
    }

    irq_state_t state = irq_save();
    struct thread *self = thread_current();
    if (self == NULL || m->owner != self) {
        irq_restore(state);
        kprintf("[mutex] ERROR: unlock by non-owner\n");
        return;
    }

    uint8_t old_priority = self->priority;
    uint8_t base_priority = self->base_priority;
    if (old_priority != base_priority) {
        thread_set_priority_locked(self, base_priority);
    }

    m->owner = NULL;
    struct thread *waiter = wait_pop_highest(&m->waiters);
    const char *waiter_name = waiter != NULL ? waiter->name : "none";
    uint8_t waiter_priority = waiter != NULL ? waiter->priority : 0U;
    if (waiter != NULL) {
        thread_wake_locked(waiter);
    }

    bool need = thread_need_resched();
    irq_restore(state);

    if (old_priority != base_priority || waiter != NULL) {
        kprintf("[mutex] %s releases: restore p=%u -> p=%u, wake %s(p=%u)\n",
                self->name, (unsigned)old_priority, (unsigned)base_priority,
                waiter_name, (unsigned)waiter_priority);
    }

    if (need && thread_need_resched()) {
        thread_yield();
    }
}
