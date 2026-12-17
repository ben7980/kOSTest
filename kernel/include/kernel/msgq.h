#ifndef MINI_OS_KERNEL_MSGQ_H
#define MINI_OS_KERNEL_MSGQ_H

#include <stdbool.h>
#include <stdint.h>

struct thread;

#define MSGQ_NO_WAIT 0U
#define MSGQ_WAIT_FOREVER 0xFFFFFFFFU

/*
 * Fixed-slot ring message queue; storage is caller-owned.
 * 固定槽位环形消息队列；存储区由调用者提供。
 */
struct msgq {
    uint8_t *storage;
    uint32_t capacity;
    uint32_t item_size;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    struct thread *send_waiters;
    struct thread *recv_waiters;
};

/* Validate and initialize a queue over caller storage. / 校验并初始化调用者存储区上的队列。 */
bool msgq_init(struct msgq *q, void *storage, uint32_t item_size, uint32_t capacity);
/*
 * Send one fixed-size item; timeout is ticks, 0 is non-blocking, FOREVER blocks.
 * 发送一个定长元素；timeout 单位为 tick，0 不阻塞，FOREVER 永久阻塞。
 */
bool msgq_send(struct msgq *q, const void *item, uint32_t timeout_ticks);
/* ISR-safe non-blocking send; wakeups are deferred to IRQ exit. / ISR 安全非阻塞发送，唤醒延迟到 IRQ 退出调度。 */
bool msgq_send_from_isr(struct msgq *q, const void *item);
/* Receive one fixed-size item with same timeout semantics. / 接收一个定长元素，超时语义相同。 */
bool msgq_recv(struct msgq *q, void *item, uint32_t timeout_ticks);
/* Pointer convenience helpers require item_size == sizeof(void *). / 指针便捷接口要求元素大小为 sizeof(void *)。 */
bool msgq_send_ptr(struct msgq *q, void *ptr, uint32_t timeout_ticks);
bool msgq_recv_ptr(struct msgq *q, void **out, uint32_t timeout_ticks);

#endif
