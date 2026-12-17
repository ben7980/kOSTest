#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/irq.h"
#include "bsp/timer.h"
#include "kernel/msgq.h"
#include "kernel/thread.h"

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        dst[i] = src[i];
    }
}

static uint8_t *slot_at(struct msgq *q, uint32_t index)
{
    return q->storage + (size_t)index * (size_t)q->item_size;
}

static uint32_t next_slot(const struct msgq *q, uint32_t index)
{
    index++;
    return index == q->capacity ? 0U : index;
}

static bool queue_valid(const struct msgq *q)
{
    return q != NULL && q->storage != NULL && q->capacity > 0 && q->item_size > 0;
}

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

static void wait_purge(struct thread **head)
{
    struct thread **link = head;
    while (*link != NULL) {
        struct thread *t = *link;
        if (t->state != THREAD_BLOCKED) {
            *link = t->wait_next;
            t->wait_next = NULL;
        } else {
            link = &t->wait_next;
        }
    }
}

static struct thread *wait_pop_highest(struct thread **head)
{
    wait_purge(head);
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

static void wake_one(struct thread **head)
{
    struct thread *waiter = wait_pop_highest(head);
    if (waiter != NULL) {
        thread_wake_locked(waiter);
    }
}

static bool enqueue_locked(struct msgq *q, const void *item)
{
    if (q->count >= q->capacity) {
        return false;
    }

    copy_bytes(slot_at(q, q->tail), (const uint8_t *)item, q->item_size);
    q->tail = next_slot(q, q->tail);
    q->count++;
    wake_one(&q->recv_waiters);
    return true;
}

static bool dequeue_locked(struct msgq *q, void *item)
{
    if (q->count == 0) {
        return false;
    }

    copy_bytes((uint8_t *)item, slot_at(q, q->head), q->item_size);
    q->head = next_slot(q, q->head);
    q->count--;
    wake_one(&q->send_waiters);
    return true;
}

bool msgq_init(struct msgq *q, void *storage, uint32_t item_size, uint32_t capacity)
{
    if (q == NULL || storage == NULL || item_size == 0 || capacity == 0) {
        return false;
    }

    q->storage = (uint8_t *)storage;
    q->capacity = capacity;
    q->item_size = item_size;
    q->head = 0;
    q->tail = 0;
    q->count = 0;
    q->send_waiters = NULL;
    q->recv_waiters = NULL;
    return true;
}

bool msgq_send_from_isr(struct msgq *q, const void *item)
{
    if (!queue_valid(q) || item == NULL) {
        return false;
    }

    irq_state_t state = irq_save();
    bool ok = enqueue_locked(q, item);
    irq_restore(state);
    return ok;
}

bool msgq_send(struct msgq *q, const void *item, uint32_t timeout_ticks)
{
    if (!queue_valid(q) || item == NULL) {
        return false;
    }
    if (timeout_ticks != MSGQ_NO_WAIT &&
        !thread_blocking_allowed("msgq_send")) {
        return false;
    }

    bool can_yield = arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    uint64_t deadline = 0;
    if (timeout_ticks != MSGQ_NO_WAIT && timeout_ticks != MSGQ_WAIT_FOREVER) {
        deadline = timer_get_ticks() + timeout_ticks;
    }

    for (;;) {
        if (enqueue_locked(q, item)) {
            bool need = thread_need_resched();
            irq_restore(state);
            if (can_yield && need && thread_need_resched()) {
                thread_yield();
            }
            return true;
        }

        if (timeout_ticks == MSGQ_NO_WAIT) {
            irq_restore(state);
            return false;
        }

        uint64_t now = timer_get_ticks();
        if (timeout_ticks != MSGQ_WAIT_FOREVER && now >= deadline) {
            irq_restore(state);
            return false;
        }

        uint32_t remaining = 0;
        if (timeout_ticks != MSGQ_WAIT_FOREVER) {
            uint64_t left = deadline - now;
            remaining = left > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)left;
        }

        struct thread *self = thread_current();
        if (self == NULL) {
            irq_restore(state);
            return false;
        }

        wait_push(&q->send_waiters, self);
        if (!thread_block_current_locked_timed(remaining)) {
            wait_remove(&q->send_waiters, self);
            irq_restore(state);
            return false;
        }
        wait_remove(&q->send_waiters, self);
    }
}

bool msgq_recv(struct msgq *q, void *item, uint32_t timeout_ticks)
{
    if (!queue_valid(q) || item == NULL) {
        return false;
    }
    if (timeout_ticks != MSGQ_NO_WAIT &&
        !thread_blocking_allowed("msgq_recv")) {
        return false;
    }

    bool can_yield = arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    uint64_t deadline = 0;
    if (timeout_ticks != MSGQ_NO_WAIT && timeout_ticks != MSGQ_WAIT_FOREVER) {
        deadline = timer_get_ticks() + timeout_ticks;
    }

    for (;;) {
        if (dequeue_locked(q, item)) {
            bool need = thread_need_resched();
            irq_restore(state);
            if (can_yield && need && thread_need_resched()) {
                thread_yield();
            }
            return true;
        }

        if (timeout_ticks == MSGQ_NO_WAIT) {
            irq_restore(state);
            return false;
        }

        uint64_t now = timer_get_ticks();
        if (timeout_ticks != MSGQ_WAIT_FOREVER && now >= deadline) {
            irq_restore(state);
            return false;
        }

        uint32_t remaining = 0;
        if (timeout_ticks != MSGQ_WAIT_FOREVER) {
            uint64_t left = deadline - now;
            remaining = left > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)left;
        }

        struct thread *self = thread_current();
        if (self == NULL) {
            irq_restore(state);
            return false;
        }

        wait_push(&q->recv_waiters, self);
        if (!thread_block_current_locked_timed(remaining)) {
            wait_remove(&q->recv_waiters, self);
            irq_restore(state);
            return false;
        }
        wait_remove(&q->recv_waiters, self);
    }
}

bool msgq_send_ptr(struct msgq *q, void *ptr, uint32_t timeout_ticks)
{
    if (!queue_valid(q) || q->item_size != sizeof(void *)) {
        return false;
    }
    return msgq_send(q, &ptr, timeout_ticks);
}

bool msgq_recv_ptr(struct msgq *q, void **out, uint32_t timeout_ticks)
{
    if (!queue_valid(q) || out == NULL || q->item_size != sizeof(void *)) {
        return false;
    }
    return msgq_recv(q, out, timeout_ticks);
}
