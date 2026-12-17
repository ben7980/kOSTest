#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/cpu.h"
#include "arch/irq.h"
#include "arch/trap.h"
#include "bsp/board.h"
#include "bsp/timer.h"
#include "kernel/kprintf.h"
#include "kernel/pmm.h"
#include "kernel/thread.h"

/*
 * mini-os 当前能力与性能概览（第 0~8 阶段）
 *
 * 运行环境与边界
 * - AArch64 EL1h 裸机、单核、QEMU virt；C + 少量汇编，-ffreestanding，无 libc。
 * - 无 MMU/虚拟内存、无用户态/系统调用、无 SMP；调度支持 32 级静态优先级。
 * - 当前演示选择“调度器”路线；UART 只有轮询发送，没有接收中断/命令行。
 *
 * 已具备的能力
 * - 启动：boot.S 设置 SP_EL1、清 bss；2 KiB 对齐异常向量表；GDB 远程调试符号。
 * - 串口：PL011 UART0 115200 8N1；kprintf 支持常用整数、字符串和指针格式。
 * - 中断：GICv2 + Generic Timer PPI30，100 Hz；IRQ 入口保存 x0-x30/ELR/SPSR；
 *   arch_irq_save()/arch_irq_restore() 维护嵌套层数，阻塞接口拒绝关中断调用。
 * - 内存：起始/大小/顶部预留由 BSP 的 BOARD_RAM_* 宏提供；4 KiB 页、位图 PMM；
 *   alloc/free 带范围、对齐、内核保留区和重复释放检查，启动时做 4 页自检。
 * - 线程：最多 4 个 TCB，每个 16 KiB 独立内核栈；READY/RUNNING/BLOCKED 状态机，
 *   32 级优先级抢占 + 同优先级 RR，并保留 thread_yield()；os_delay()/os_sleep()
 *   按 tick 阻塞，高优先级线程到期后可立即抢占；新线程经 trampoline 启动，
 *   退出后自动切到下一个最高优先级 READY 线程。
 *
 * 调度与性能
 * - tick=10 ms，同优先级时间片 25 tick=250 ms；每 tick 检查阻塞链表到期项，
 *   ready_enqueue() 在发现更高优先级线程时设置 need_resched，下一 tick 抢占。
 * - 就绪队列为 32 条环形队列 + 32 位 bitmap；ready_dequeue_highest() 用 ctz
 *   选择最高优先级，队列操作 O(1)，每队列最多 MAX_THREADS=4 个 TCB。
 * - context_switch 只保存 x19-x30 共 12 个通用寄存器 + SP，栈帧 96 B，不保存
 *   FP/SIMD；核心切换约 18 条指令，适合当前不使用浮点的轻量内核线程。
 * - kprintf 轮询发送且不关 IRQ；115200 下约 60 字符一行理论占用 ~5 ms。
 *   Stage 8 演示让低优先级线程跨 tick 打印，高优先级唤醒时可打断其输出。
 *
 * 资源与复杂度
 * - 当前构建内核镜像结束约 0x40025390（~149 KiB）；PMM 可用 32512 页，启动后
 *   空闲 32474 页（约 126.9 MiB）；线程栈静态占 4 x 16 KiB = 64 KiB。
 * - alloc_page 为带 search_hint 的首次适配，空闲时接近 O(1)，最坏 O(32768)
 *   次位测试；free_page 为 O(1) 位清除；kprintf 为轮询发送，单行输出阻塞。
 *
 * 注意：以上地址、空闲页数和吞吐为本机当前构建/QEMU 的观测值；修改代码、
 * 链接布局或 QEMU 参数后会变化，应以启动日志中的实际输出为准。
 */

#define TEST_PAGES 4
#define DEMO_PRIORITY_HIGH 4
#define DEMO_PRIORITY_LOW 20

static volatile bool low_priority_printing;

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

static bool irq_nesting_selftest(void)
{
    uint32_t nest_before = arch_irq_nest();
    bool irq_before = arch_irq_enabled();

    irq_state_t outer = irq_save();
    bool outer_disabled = !arch_irq_enabled();
    irq_state_t middle = irq_save();
    irq_state_t inner = irq_save();
    bool depth_ok = arch_irq_nest() == nest_before + 3U;

    irq_restore(inner);
    bool still_disabled_1 = !arch_irq_enabled();
    irq_restore(middle);
    bool still_disabled_2 = !arch_irq_enabled();
    irq_restore(outer);

    bool daif_ok = arch_irq_enabled() == irq_before;
    bool nest_ok = arch_irq_nest() == nest_before;
    bool ok = outer_disabled && depth_ok && still_disabled_1 &&
              still_disabled_2 && daif_ok && nest_ok;

    kprintf("[irq] nested guard self-test %s (depth=3, restored=%s)\n",
            ok ? "PASSED" : "FAILED",
            arch_irq_enabled() ? "enabled" : "disabled");
    return ok;
}

static void thread_high(void)
{
    if (!irq_nesting_selftest()) {
        for (;;) {
            arch_wfi();
        }
    }

    for (;;) {
        uint64_t start = timer_get_ticks();
        kprintf("[prio] H(high,p=%u) sleeping from tick=%llu\n",
                (unsigned)DEMO_PRIORITY_HIGH,
                (unsigned long long)start);
        os_delay(100);

        uint64_t woke = timer_get_ticks();
        kprintf("[prio] H(high,p=%u) woke tick=%llu elapsed=%llu low_printing=%d\n",
                (unsigned)DEMO_PRIORITY_HIGH,
                (unsigned long long)woke,
                (unsigned long long)(woke - start),
                low_priority_printing ? 1 : 0);
    }
}

static void thread_low(void)
{
    uint64_t next_print = 99;

    for (;;) {
        uint64_t now = timer_get_ticks();
        if (now >= next_print) {
            next_print += 100;
            low_priority_printing = true;
            kprintf("[prio] L(low,p=%u) printing at tick=%llu: ",
                    (unsigned)DEMO_PRIORITY_LOW,
                    (unsigned long long)now);

            /* 故意跨多个 tick 输出，留出高优先级线程抢占的窗口。 */
            for (int chunk = 0; chunk < 4; chunk++) {
                kprintf("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789");
                uint64_t tick = timer_get_ticks();
                while (timer_get_ticks() == tick) {
                    /* busy wait one tick */
                }
            }
            kprintf("\n");
            low_priority_printing = false;
        }
    }
}

void kmain(void)
{
    arch_trap_init();
    board_init();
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
    kprintf("[mini-os] Stage 5: preemptive round-robin scheduler (%d-tick timeslice).\n",
            THREAD_TIMESLICE_TICKS);
    kprintf("[mini-os] Stage 7: blocking delay with READY/RUNNING/BLOCKED states.\n");
    kprintf("[mini-os] Stage 8: priority preemption, 32 ready queues, nested IRQ guards.\n");

    int h_id = thread_create_with_priority("H", thread_high, DEMO_PRIORITY_HIGH);
    int l_id = thread_create_with_priority("L", thread_low, DEMO_PRIORITY_LOW);
    if (h_id < 0 || l_id < 0) {
        kprintf("[thread] ERROR: failed to create threads\n");
        for (;;) {
            arch_wfi();
        }
    }

    kprintf("[thread] scheduler ready: H id=%d p=%u, L id=%d p=%u, priority preemptive\n",
            h_id, (unsigned)DEMO_PRIORITY_HIGH,
            l_id, (unsigned)DEMO_PRIORITY_LOW);
    kprintf("[thread] starting priority threads (Ctrl-A X to quit)\n");

    arch_irq_enable();
    thread_start();
}
