#ifndef MINI_OS_KERNEL_MAILBOX_H
#define MINI_OS_KERNEL_MAILBOX_H

#include <stdbool.h>
#include <stdint.h>

struct thread;

#define MAILBOX_NO_WAIT 0U
#define MAILBOX_WAIT_FOREVER 0xFFFFFFFFU

/*
 * 单槽邮箱：存储区由调用者提供，支持定长数据或指针便捷接口。
 * send 在槽满时阻塞，recv 在槽空时阻塞；等待者按优先级唤醒。
 * Single-slot mailbox over caller-owned storage with fixed-byte and pointer helpers.
 * send blocks while full and recv blocks while empty; waiters wake by priority.
 */
struct mailbox {
    uint8_t *storage;
    uint32_t item_size;
    bool full;
    bool ptr_mode;
    struct thread *send_waiters;
    struct thread *recv_waiters;
    uint64_t send_count;
    uint64_t recv_count;
};

bool mailbox_init(struct mailbox *mailbox, void *storage, uint32_t item_size);
bool mailbox_init_ptr(struct mailbox *mailbox, void *storage);
/*
 * timeout 单位为 tick；0 为非阻塞，MAILBOX_WAIT_FOREVER 永久阻塞。
 * `_from_isr` 为 ISR 安全非阻塞版本，只更新状态并唤醒 READY 线程，不让位。
 * timeout is in ticks; 0 is non-blocking and MAILBOX_WAIT_FOREVER blocks forever.
 * `_from_isr` variants are ISR-safe, non-blocking, and defer scheduling to IRQ exit.
 */
bool mailbox_send(struct mailbox *mailbox, const void *item, uint32_t timeout_ticks);
bool mailbox_recv(struct mailbox *mailbox, void *item, uint32_t timeout_ticks);
bool mailbox_send_from_isr(struct mailbox *mailbox, const void *item);
bool mailbox_recv_from_isr(struct mailbox *mailbox, void *item);
/* 指针接口要求 mailbox_init_ptr() 初始化。 / Pointer helpers require mailbox_init_ptr(). */
bool mailbox_send_ptr(struct mailbox *mailbox, void *ptr, uint32_t timeout_ticks);
bool mailbox_recv_ptr(struct mailbox *mailbox, void **out, uint32_t timeout_ticks);
bool mailbox_send_ptr_from_isr(struct mailbox *mailbox, void *ptr);
bool mailbox_recv_ptr_from_isr(struct mailbox *mailbox, void **out);
void mailbox_diag_print(const char *name, const struct mailbox *mailbox);

#endif
