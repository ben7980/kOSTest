#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/spinlock.h"
#include "bsp/board.h"
#include "kernel/pmm.h"

extern char __kernel_start[];
extern char __kernel_end[];

#define PHYS_RAM_START      BOARD_RAM_START
#define PHYS_RAM_SIZE       BOARD_RAM_SIZE
#define PHYS_RAM_END        BOARD_RAM_END
#define PMM_RESERVED_TOP    BOARD_RAM_RESERVED_TOP

#define MAX_PAGES           (PHYS_RAM_SIZE / PAGE_SIZE)
#define BITMAP_WORDS        (MAX_PAGES / 64UL)

static uint64_t page_bitmap[BITMAP_WORDS];
static uint64_t first_usable_page;
static uint64_t usable_page_count;
static uint64_t free_page_count;
static uint64_t search_hint;
static struct spinlock pmm_lock = SPINLOCK_INITIALIZER;

static bool bitmap_test(uint64_t page)
{
    return (page_bitmap[page / 64UL] & (1ULL << (page % 64UL))) != 0;
}

static void bitmap_set(uint64_t page)
{
    page_bitmap[page / 64UL] |= 1ULL << (page % 64UL);
}

static void bitmap_clear(uint64_t page)
{
    page_bitmap[page / 64UL] &= ~(1ULL << (page % 64UL));
}

static uint64_t align_up(uint64_t value, uint64_t align)
{
    return (value + align - 1UL) & ~(align - 1UL);
}

void pmm_init(void)
{
    uint64_t kernel_end = (uint64_t)__kernel_end;

    spin_lock_init(&pmm_lock);
    first_usable_page = (align_up(kernel_end, PAGE_SIZE) - PHYS_RAM_START) / PAGE_SIZE;
    usable_page_count = (PHYS_RAM_SIZE - PMM_RESERVED_TOP) / PAGE_SIZE;
    search_hint = first_usable_page;

    for (uint64_t i = 0; i < BITMAP_WORDS; i++) {
        page_bitmap[i] = ~0ULL;
    }

    for (uint64_t page = first_usable_page; page < usable_page_count; page++) {
        bitmap_clear(page);
    }

    free_page_count = usable_page_count - first_usable_page;
}

void *alloc_page(void)
{
    irq_state_t state = spin_lock_irqsave(&pmm_lock);
    uint64_t page = search_hint;
    uint64_t found = usable_page_count;

    for (; page < usable_page_count; page++) {
        if (!bitmap_test(page)) {
            found = page;
            break;
        }
    }

    if (found == usable_page_count) {
        for (page = first_usable_page; page < search_hint; page++) {
            if (!bitmap_test(page)) {
                found = page;
                break;
            }
        }
    }

    if (found == usable_page_count) {
        spin_unlock_irqrestore(&pmm_lock, state);
        return NULL;
    }

    bitmap_set(found);
    free_page_count--;
    search_hint = found + 1UL;

    spin_unlock_irqrestore(&pmm_lock, state);
    return (void *)(PHYS_RAM_START + found * PAGE_SIZE);
}

void free_page(void *addr)
{
    uint64_t value = (uint64_t)addr;

    if (value < PHYS_RAM_START || value >= PHYS_RAM_END - PMM_RESERVED_TOP) {
        return;
    }
    if ((value & (PAGE_SIZE - 1UL)) != 0) {
        return;
    }

    irq_state_t state = spin_lock_irqsave(&pmm_lock);
    uint64_t page = (value - PHYS_RAM_START) / PAGE_SIZE;
    if (page < first_usable_page || !bitmap_test(page)) {
        spin_unlock_irqrestore(&pmm_lock, state);
        return;
    }

    bitmap_clear(page);
    free_page_count++;
    if (page < search_hint) {
        search_hint = page;
    }
    spin_unlock_irqrestore(&pmm_lock, state);
}

uint64_t pmm_ram_start(void) { return PHYS_RAM_START; }
uint64_t pmm_ram_end(void) { return PHYS_RAM_END; }
uint64_t pmm_kernel_start(void) { return (uint64_t)__kernel_start; }
uint64_t pmm_kernel_end(void) { return (uint64_t)__kernel_end; }
uint64_t pmm_usable_pages(void) { return usable_page_count; }

uint64_t pmm_free_pages(void)
{
    irq_state_t state = spin_lock_irqsave(&pmm_lock);
    uint64_t value = free_page_count;

    spin_unlock_irqrestore(&pmm_lock, state);
    return value;
}
