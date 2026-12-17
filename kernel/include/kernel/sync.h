#ifndef MINI_OS_KERNEL_SYNC_H
#define MINI_OS_KERNEL_SYNC_H

#include <stdbool.h>
#include <stdint.h>

struct thread;

struct semaphore {
    uint32_t count;
    uint32_t max_count;
    struct thread *waiters;
};

struct mutex {
    struct thread *owner;
    struct thread *waiters;
};

/* Counting semaphore; max_count is UINT32_MAX. / 计数信号量；max_count 为 UINT32_MAX。 */
void sem_init(struct semaphore *sem, uint32_t initial_count);
/* Binary semaphore: count is 0 or 1. / 二值信号量：计数仅 0 或 1。 */
void sem_init_binary(struct semaphore *sem, bool initially_available);
/* Blocking wait, thread context only. / 阻塞等待，仅限线程上下文。 */
void sem_wait(struct semaphore *sem);
/* Thread-context post, may yield to a higher-priority waiter. / 线程上下文释放，可让位给更高优先级等待者。 */
void sem_post(struct semaphore *sem);
/* ISR-safe post: never blocks or yields. / ISR 安全释放：不阻塞、不让位。 */
void sem_post_from_isr(struct semaphore *sem);

void mutex_init(struct mutex *m);
void mutex_lock(struct mutex *m);
void mutex_unlock(struct mutex *m);

#endif
