#ifndef MINI_OS_KERNEL_PMM_H
#define MINI_OS_KERNEL_PMM_H

#include <stdint.h>

#define PAGE_SIZE 0x1000UL

void pmm_init(void);
void *alloc_page(void);
void free_page(void *addr);

uint64_t pmm_ram_start(void);
uint64_t pmm_ram_end(void);
uint64_t pmm_kernel_start(void);
uint64_t pmm_kernel_end(void);
uint64_t pmm_usable_pages(void);
uint64_t pmm_free_pages(void);

#endif
