#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gic.h"
#include "kprintf.h"
#include "pmm.h"
#include "thread.h"
#include "timer.h"
#include "trap.h"
#include "uart.h"

#define TEST_PAGES 4

static bool page_fill_and_check(void *page, uint8_t seed)
{
    volatile uint8_t *p = (volatile uint8_t *)page;

    for (size_t i = 0; i < PAGE_SIZE; i++) {
        p[i] = (uint8_t)(seed + (uint8_t)(i * 7U));
    }
    for (size_t i = 0; i < PAGE_SIZE; i++) {
        if (p[i] != (uint8_t)(seed + (uint8_t)(i * 7U))) {
            return false;
        }
    }
    return true;
}

static bool pages_overlap(const void *a, const void *b)
{
    uintptr_t start_a = (uintptr_t)a;
    uintptr_t start_b = (uintptr_t)b;
    return start_a < start_b + PAGE_SIZE && start_b < start_a + PAGE_SIZE;
}

static bool pmm_selftest(void)
{
    void *pages[TEST_PAGES] = { NULL };
    void *reused[TEST_PAGES] = { NULL };
    uint64_t free_before = pmm_free_pages();
    bool ok = true;

    kprintf("[pmm] free pages before alloc: %llu\n",
            (unsigned long long)free_before);

    for (int i = 0; i < TEST_PAGES; i++) {
        pages[i] = alloc_page();
        if (pages[i] == NULL) {
            kprintf("[pmm] alloc_page failed at index %d\n", i);
            ok = false;
            goto cleanup;
        }
        kprintf("[pmm] alloc[%d] = %p\n", i, pages[i]);

        if (((uintptr_t)pages[i] & (PAGE_SIZE - 1UL)) != 0) {
            kprintf("[pmm] ERROR: unaligned page %p\n", pages[i]);
            ok = false;
        }
        if ((uintptr_t)pages[i] < pmm_kernel_end()) {
            kprintf("[pmm] ERROR: page %p overlaps kernel [0x%llx, 0x%llx)\n",
                    pages[i],
                    (unsigned long long)pmm_kernel_start(),
                    (unsigned long long)pmm_kernel_end());
            ok = false;
        }
        for (int j = 0; j < i; j++) {
            if (pages_overlap(pages[i], pages[j])) {
                kprintf("[pmm] ERROR: alloc[%d] overlaps alloc[%d]\n", i, j);
                ok = false;
            }
        }
    }

    for (int i = 0; i < TEST_PAGES; i++) {
        if (!page_fill_and_check(pages[i], (uint8_t)(0xA5U + (uint8_t)i))) {
            kprintf("[pmm] ERROR: data verification failed on %p\n", pages[i]);
            ok = false;
        }
    }
    if (ok) {
        kprintf("[pmm] wrote and verified %d pages x %lu bytes\n",
                TEST_PAGES, (unsigned long)PAGE_SIZE);
    }

    if (pmm_free_pages() != free_before - TEST_PAGES) {
        kprintf("[pmm] ERROR: free count after alloc = %llu, expected %llu\n",
                (unsigned long long)pmm_free_pages(),
                (unsigned long long)(free_before - TEST_PAGES));
        ok = false;
    }

cleanup:
    for (int i = 0; i < TEST_PAGES; i++) {
        if (pages[i] != NULL) {
            free_page(pages[i]);
            pages[i] = NULL;
        }
    }

    if (pmm_free_pages() != free_before) {
        kprintf("[pmm] ERROR: free count after free = %llu, expected %llu\n",
                (unsigned long long)pmm_free_pages(),
                (unsigned long long)free_before);
        ok = false;
    } else {
        kprintf("[pmm] freed all pages, free pages restored: %llu\n",
                (unsigned long long)pmm_free_pages());
    }

    for (int i = 0; i < TEST_PAGES; i++) {
        reused[i] = alloc_page();
        if (reused[i] == NULL) {
            kprintf("[pmm] ERROR: realloc failed at index %d\n", i);
            ok = false;
            break;
        }
        kprintf("[pmm] realloc[%d] = %p\n", i, reused[i]);
    }

    for (int i = 0; i < TEST_PAGES; i++) {
        if (reused[i] != NULL) {
            free_page(reused[i]);
            reused[i] = NULL;
        }
    }

    if (pmm_free_pages() != free_before) {
        kprintf("[pmm] ERROR: free count after realloc/free = %llu, expected %llu\n",
                (unsigned long long)pmm_free_pages(),
                (unsigned long long)free_before);
        ok = false;
    }

    return ok;
}

static void wait_ticks(uint64_t duration)
{
    uint64_t target = timer_get_ticks() + duration;
    while (timer_get_ticks() < target) {
        __asm__ volatile("wfi");
    }
}

static void thread_a(void)
{
    uint64_t cycles = 0;

    for (;;) {
        wait_ticks(timer_hz());
        cycles++;
        kprintf("[thread] Thread A running (cycles=%llu, tick=%llu)\n",
                (unsigned long long)cycles,
                (unsigned long long)timer_get_ticks());
        thread_yield();
    }
}

static void thread_b(void)
{
    uint64_t cycles = 0;

    for (;;) {
        wait_ticks(timer_hz());
        cycles++;
        kprintf("[thread] Thread B running (cycles=%llu, tick=%llu)\n",
                (unsigned long long)cycles,
                (unsigned long long)timer_get_ticks());
        thread_yield();
    }
}

void kmain(void)
{
    uart_init();
    vectors_init();
    gic_init();
    timer_init();
    pmm_init();
    thread_init();

    kprintf("\n");
    kprintf("[mini-os] Hello OS!\n");
    kprintf("[mini-os] Stage 3: memory layout and bitmap page allocator.\n");
    kprintf("[pmm] RAM: 0x%llx - 0x%llx (%llu MiB)\n",
            (unsigned long long)pmm_ram_start(),
            (unsigned long long)pmm_ram_end(),
            (unsigned long long)((pmm_ram_end() - pmm_ram_start()) / (1024UL * 1024UL)));
    kprintf("[pmm] kernel image: 0x%llx - 0x%llx\n",
            (unsigned long long)pmm_kernel_start(),
            (unsigned long long)pmm_kernel_end());
    kprintf("[pmm] page size: %lu bytes, usable pages: %llu, free pages: %llu\n",
            (unsigned long)PAGE_SIZE,
            (unsigned long long)pmm_usable_pages(),
            (unsigned long long)pmm_free_pages());

    if (pmm_selftest()) {
        kprintf("[pmm] allocator self-test PASSED\n");
    } else {
        kprintf("[pmm] allocator self-test FAILED\n");
    }

    kprintf("[mini-os] Stage 2: exception vectors + GICv2 + generic timer (%llu Hz).\n",
            (unsigned long long)timer_hz());
    kprintf("[mini-os] Stage 4: kernel threads with independent stacks.\n");

    int a_id = thread_create("A", thread_a);
    int b_id = thread_create("B", thread_b);
    if (a_id < 0 || b_id < 0) {
        kprintf("[thread] ERROR: failed to create threads\n");
        for (;;) {
            __asm__ volatile("wfi");
        }
    }

    kprintf("[thread] scheduler ready: A id=%d, B id=%d, cooperative round-robin\n",
            a_id, b_id);
    kprintf("[thread] starting threads (Ctrl-A X to quit)\n");

    irq_enable();
    thread_start();
}
