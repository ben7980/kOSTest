#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/irq.h"
#include "bsp/timer.h"
#include "kernel/kprintf.h"
#include "kernel/mailbox.h"
#include "kernel/thread.h"

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        dst[i] = src[i];
    }
}

static bool mailbox_valid(const struct mailbox *mailbox)
{
    return mailbox != NULL && mailbox->storage != NULL && mailbox->item_size > 0;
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

static uint32_t wait_count(const struct thread *head)
{
    uint32_t count = 0;

    for (const struct thread *t = head; t != NULL; t = t->wait_next) {
        count++;
    }
    return count;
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

static bool mailbox_send_locked(struct mailbox *mailbox, const void *item)
{
    if (mailbox->full) {
        return false;
    }

    copy_bytes(mailbox->storage, (const uint8_t *)item, mailbox->item_size);
    mailbox->full = true;
    mailbox->send_count++;
    wake_one(&mailbox->recv_waiters);
    return true;
}

static bool mailbox_recv_locked(struct mailbox *mailbox, void *item)
{
    if (!mailbox->full) {
        return false;
    }

    copy_bytes((uint8_t *)item, mailbox->storage, mailbox->item_size);
    mailbox->full = false;
    mailbox->recv_count++;
    wake_one(&mailbox->send_waiters);
    return true;
}

static bool copy_bytes_valid(const struct mailbox *mailbox, const void *item)
{
    return mailbox_valid(mailbox) && item != NULL &&
           (!mailbox->ptr_mode || mailbox->item_size == sizeof(void *));
}

bool mailbox_init(struct mailbox *mailbox, void *storage, uint32_t item_size)
{
    if (mailbox == NULL || storage == NULL || item_size == 0) {
        return false;
    }

    mailbox->storage = (uint8_t *)storage;
    mailbox->item_size = item_size;
    mailbox->full = false;
    mailbox->ptr_mode = false;
    mailbox->send_waiters = NULL;
    mailbox->recv_waiters = NULL;
    mailbox->send_count = 0;
    mailbox->recv_count = 0;
    return true;
}

bool mailbox_init_ptr(struct mailbox *mailbox, void *storage)
{
    if (mailbox == NULL || storage == NULL) {
        return false;
    }

    mailbox->storage = (uint8_t *)storage;
    mailbox->item_size = (uint32_t)sizeof(void *);
    mailbox->full = false;
    mailbox->ptr_mode = true;
    mailbox->send_waiters = NULL;
    mailbox->recv_waiters = NULL;
    mailbox->send_count = 0;
    mailbox->recv_count = 0;
    return true;
}

bool mailbox_send_from_isr(struct mailbox *mailbox, const void *item)
{
    if (!copy_bytes_valid(mailbox, item)) {
        return false;
    }

    irq_state_t state = irq_save();
    bool ok = mailbox_send_locked(mailbox, item);
    irq_restore(state);
    return ok;
}

bool mailbox_recv_from_isr(struct mailbox *mailbox, void *item)
{
    if (!copy_bytes_valid(mailbox, item)) {
        return false;
    }

    irq_state_t state = irq_save();
    bool ok = mailbox_recv_locked(mailbox, item);
    irq_restore(state);
    return ok;
}

bool mailbox_send(struct mailbox *mailbox, const void *item, uint32_t timeout_ticks)
{
    if (!copy_bytes_valid(mailbox, item)) {
        return false;
    }
    if (timeout_ticks != MAILBOX_NO_WAIT && !thread_blocking_allowed("mailbox_send")) {
        return false;
    }

    bool can_yield = arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    uint64_t deadline = 0;
    if (timeout_ticks != MAILBOX_NO_WAIT && timeout_ticks != MAILBOX_WAIT_FOREVER) {
        deadline = timer_get_ticks() + timeout_ticks;
    }

    for (;;) {
        if (mailbox_send_locked(mailbox, item)) {
            bool need = thread_need_resched();
            irq_restore(state);
            if (can_yield && need && thread_need_resched()) {
                thread_yield();
            }
            return true;
        }

        if (timeout_ticks == MAILBOX_NO_WAIT) {
            irq_restore(state);
            return false;
        }

        uint64_t now = timer_get_ticks();
        if (timeout_ticks != MAILBOX_WAIT_FOREVER && now >= deadline) {
            irq_restore(state);
            return false;
        }

        uint32_t remaining = 0;
        if (timeout_ticks != MAILBOX_WAIT_FOREVER) {
            uint64_t left = deadline - now;
            remaining = left > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)left;
        }

        struct thread *self = thread_current();
        if (self == NULL) {
            irq_restore(state);
            return false;
        }

        wait_push(&mailbox->send_waiters, self);
        if (!thread_block_current_locked_timed(remaining)) {
            wait_remove(&mailbox->send_waiters, self);
            irq_restore(state);
            return false;
        }
        wait_remove(&mailbox->send_waiters, self);
    }
}

bool mailbox_recv(struct mailbox *mailbox, void *item, uint32_t timeout_ticks)
{
    if (!copy_bytes_valid(mailbox, item)) {
        return false;
    }
    if (timeout_ticks != MAILBOX_NO_WAIT && !thread_blocking_allowed("mailbox_recv")) {
        return false;
    }

    bool can_yield = arch_irq_nest() == 0 && arch_irq_enabled();
    irq_state_t state = irq_save();
    uint64_t deadline = 0;
    if (timeout_ticks != MAILBOX_NO_WAIT && timeout_ticks != MAILBOX_WAIT_FOREVER) {
        deadline = timer_get_ticks() + timeout_ticks;
    }

    for (;;) {
        if (mailbox_recv_locked(mailbox, item)) {
            bool need = thread_need_resched();
            irq_restore(state);
            if (can_yield && need && thread_need_resched()) {
                thread_yield();
            }
            return true;
        }

        if (timeout_ticks == MAILBOX_NO_WAIT) {
            irq_restore(state);
            return false;
        }

        uint64_t now = timer_get_ticks();
        if (timeout_ticks != MAILBOX_WAIT_FOREVER && now >= deadline) {
            irq_restore(state);
            return false;
        }

        uint32_t remaining = 0;
        if (timeout_ticks != MAILBOX_WAIT_FOREVER) {
            uint64_t left = deadline - now;
            remaining = left > 0xFFFFFFFFULL ? 0xFFFFFFFFU : (uint32_t)left;
        }

        struct thread *self = thread_current();
        if (self == NULL) {
            irq_restore(state);
            return false;
        }

        wait_push(&mailbox->recv_waiters, self);
        if (!thread_block_current_locked_timed(remaining)) {
            wait_remove(&mailbox->recv_waiters, self);
            irq_restore(state);
            return false;
        }
        wait_remove(&mailbox->recv_waiters, self);
    }
}

bool mailbox_send_ptr(struct mailbox *mailbox, void *ptr, uint32_t timeout_ticks)
{
    if (!mailbox_valid(mailbox) || !mailbox->ptr_mode) {
        return false;
    }
    return mailbox_send(mailbox, &ptr, timeout_ticks);
}

bool mailbox_recv_ptr(struct mailbox *mailbox, void **out, uint32_t timeout_ticks)
{
    if (!mailbox_valid(mailbox) || !mailbox->ptr_mode || out == NULL) {
        return false;
    }
    void *value = NULL;
    bool ok = mailbox_recv(mailbox, &value, timeout_ticks);
    if (ok) {
        *out = value;
    }
    return ok;
}

bool mailbox_send_ptr_from_isr(struct mailbox *mailbox, void *ptr)
{
    if (!mailbox_valid(mailbox) || !mailbox->ptr_mode) {
        return false;
    }
    return mailbox_send_from_isr(mailbox, &ptr);
}

bool mailbox_recv_ptr_from_isr(struct mailbox *mailbox, void **out)
{
    if (!mailbox_valid(mailbox) || !mailbox->ptr_mode || out == NULL) {
        return false;
    }
    void *value = NULL;
    bool ok = mailbox_recv_from_isr(mailbox, &value);
    if (ok) {
        *out = value;
    }
    return ok;
}

void mailbox_diag_print(const char *name, const struct mailbox *mailbox)
{
    if (mailbox == NULL) {
        return;
    }

    irq_state_t state = irq_save();
    bool full = mailbox->full;
    bool ptr_mode = mailbox->ptr_mode;
    uint32_t item_size = mailbox->item_size;
    uint64_t sends = mailbox->send_count;
    uint64_t recvs = mailbox->recv_count;
    uint32_t send_waiters = wait_count(mailbox->send_waiters);
    uint32_t recv_waiters = wait_count(mailbox->recv_waiters);
    irq_restore(state);

    kprintf("[mailbox] %s mode=%s item_size=%u full=%s send_waiters=%u recv_waiters=%u sends=%llu recvs=%llu\n",
            name != NULL ? name : "?",
            ptr_mode ? "ptr" : "fixed",
            (unsigned)item_size,
            full ? "true" : "false",
            (unsigned)send_waiters,
            (unsigned)recv_waiters,
            (unsigned long long)sends,
            (unsigned long long)recvs);
}
