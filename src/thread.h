#ifndef MINI_OS_THREAD_H
#define MINI_OS_THREAD_H

#include <stdint.h>

#define MAX_THREADS 4
#define THREAD_STACK_SIZE 0x4000UL
#define THREAD_STACK_WORDS (THREAD_STACK_SIZE / sizeof(uint64_t))

typedef void (*thread_entry_t)(void);

enum thread_state {
    THREAD_UNUSED = 0,
    THREAD_READY,
    THREAD_RUNNING,
};

struct thread {
    uint64_t *sp;
    uint64_t stack[THREAD_STACK_WORDS] __attribute__((aligned(16)));
    const char *name;
    thread_entry_t entry;
    uint64_t id;
    enum thread_state state;
    int used;
};

void thread_init(void);
int thread_create(const char *name, thread_entry_t entry);
void thread_start(void) __attribute__((noreturn));
void thread_yield(void);
void thread_exit(void) __attribute__((noreturn));

struct thread *thread_current(void);

#endif
