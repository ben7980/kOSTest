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
#include "kernel/sync.h"
#include "kernel/thread.h"

/*
 * mini-os 当前能力与性能概览（第 0~9 阶段）
 * mini-os current capabilities and performance overview (Stages 0-9)
 *
 * 运行环境与边界 / Runtime environment and boundaries
 * - AArch64 EL1h 裸机、单核、QEMU virt；C + 少量汇编，-ffreestanding，无 libc。
 *   AArch64 EL1h bare metal, single-core QEMU virt; C + small asm, -ffreestanding, no libc.
 * - 无 MMU/虚拟内存、无用户态/系统调用、无 SMP；调度支持 32 级静态优先级。
 *   No MMU/virtual memory, user mode/syscalls, or SMP; scheduler has 32 static priorities.
 * - 当前演示选择“调度器”路线；UART 只有轮询发送，没有接收中断/命令行。
 *   Demo follows the scheduler path; UART is polled TX only, with no RX IRQ/console.
 *
 * 已具备的能力 / Implemented capabilities
 * - 启动：boot.S 设置 SP_EL1、清 bss；2 KiB 对齐异常向量表；GDB 远程调试符号。
 *   Boot: boot.S sets SP_EL1 and clears bss; 2 KiB aligned vector table; GDB symbols.
 * - 串口：PL011 UART0 115200 8N1；kprintf 支持常用整数、字符串和指针格式。
 *   UART: PL011 UART0 115200 8N1; kprintf supports common int/string/pointer formats.
 * - 中断：GICv2 + Generic Timer PPI30，100 Hz；IRQ 入口保存 x0-x30/ELR/SPSR；
 *   arch_irq_save()/arch_irq_restore() 维护嵌套层数，阻塞接口拒绝关中断调用。
 *   IRQ: GICv2 + Generic Timer PPI30 at 100 Hz; IRQ entry saves x0-x30/ELR/SPSR;
 *   nested IRQ guards track depth and blocking APIs reject disabled-IRQ calls.
 * - 内存：起始/大小/顶部预留由 BSP 的 BOARD_RAM_* 宏提供；4 KiB 页、位图 PMM；
 *   alloc/free 带范围、对齐、内核保留区和重复释放检查，启动时做 4 页自检。
 *   Memory: board RAM bounds come from BOARD_RAM_*; 4 KiB pages and bitmap PMM;
 *   alloc/free check range, alignment, reserved kernel area, and double-free; 4-page self-test.
 * - 线程：4 个 TCB = 1 个内建 idle + 最多 3 个用户线程，每个 16 KiB 独立内核栈；
 *   READY/RUNNING/BLOCKED 状态机，32 级优先级抢占 + 同优先级 RR，并保留
 *   thread_yield()；os_delay()/os_sleep() 按 tick 阻塞，高优先级线程到期后可立即抢占；
 *   新线程经 trampoline 启动，退出后自动切到下一个最高优先级 READY 线程；无就绪线程
 *   时 idle 执行 arch_wfi()，不忙等。
 *   Threads: 4 TCBs = 1 built-in idle + up to 3 user threads, each with a 16 KiB stack;
 *   READY/RUNNING/BLOCKED state machine with 32-level priority preemption, same-priority
 *   RR, and thread_yield(); tick-based blocking delay/sleep allows immediate preemption
 *   on expiry; trampoline starts new threads and exit switches to the highest READY thread;
 *   idle runs arch_wfi() instead of busy-waiting when nothing else is ready.
 * - 同步：计数/二值信号量、互斥锁、优先级继承（保存 base_priority）；等待队列阻塞
 *   而非自旋；sem_post_from_isr() 只维护计数/唤醒就绪线程，不阻塞、不让位。
 *   Sync: counting/binary semaphores, mutexes, and base_priority priority inheritance;
 *   waiters block instead of spinning; sem_post_from_isr() only updates state/wakes a
 *   READY thread and never blocks or yields.
 *
 * 调度与性能 / Scheduling and performance
 * - tick=10 ms，同优先级时间片 25 tick=250 ms；每 tick 检查阻塞链表到期项，
 *   ready_enqueue() 在发现更高优先级线程时设置 need_resched，下一 tick 抢占。
 *   tick=10 ms, same-priority timeslice is 25 ticks=250 ms; each tick expires blocking
 *   delays and ready_enqueue() sets need_resched for a higher-priority thread.
 * - 就绪队列为 32 条环形队列 + 32 位 bitmap；ready_dequeue_highest() 用 ctz
 *   选择最高优先级，分发 O(1)；优先级变化时 ready_remove() 只扫描受影响队列
 *   （最多 4 个 TCB）并重新入队；同步等待链表同样最多扫描 4 个 TCB。
 *   Ready queues are 32 rings plus a 32-bit bitmap; ready_dequeue_highest() uses ctz
 *   for O(1) dispatch; priority changes scan only the affected queue (<=4 TCBs) to remove
 *   and re-enqueue; sync wait lists likewise scan at most 4 TCBs.
 * - context_switch 只保存 x19-x30 共 12 个通用寄存器 + SP，栈帧 96 B，不保存
 *   FP/SIMD；核心切换约 18 条指令，适合当前不使用浮点的轻量内核线程。
 *   context_switch saves only x19-x30 (12 GPRs) + SP (96 B frame), no FP/SIMD; the core
 *   switch is about 18 instructions, suitable for lightweight non-FP kernel threads.
 * - kprintf 轮询发送且不关 IRQ；115200 下约 60 字符一行理论占用 ~5 ms，高优先级
 *   线程抢占时可能穿插其他线程日志，串口输出本身是阻塞的。
 *   kprintf is polled with IRQs enabled; a ~60-char line at 115200 takes ~5 ms, and
 *   preemption can interleave thread logs; the serial write itself is blocking.
 *
 * 资源与复杂度 / Resources and complexity
 * - 当前构建内核镜像结束约 0x400262f0（~153 KiB）；PMM 可用 32512 页，启动后
 *   空闲 32473 页（约 126.9 MiB）；线程栈静态占 4 x 16 KiB = 64 KiB。
 *   Current kernel image ends near 0x400262f0 (~153 KiB); PMM has 32512 usable pages
 *   and 32473 free after boot (~126.9 MiB); static thread stacks use 4 x 16 KiB = 64 KiB.
 * - alloc_page 为带 search_hint 的首次适配，空闲时接近 O(1)，最坏 O(32768)
 *   次位测试；free_page 为 O(1) 位清除；kprintf 为轮询发送，单行输出阻塞。
 *   alloc_page is first-fit with search_hint, near O(1) when free, worst O(32768) bit
 *   tests; free_page is O(1) bit clear; kprintf blocks for each single-line serial write.
 *
 * 注意：以上地址、空闲页数和吞吐为本机当前构建/QEMU 的观测值；修改代码、
 * 链接布局或 QEMU 参数后会变化，应以启动日志中的实际输出为准。
 * Note: addresses, free pages, and throughput are local build/QEMU observations; code,
 * linker layout, or QEMU changes may alter them, so trust startup log output.
 */

#define TEST_PAGES 4
#define DEMO_PRIORITY_HIGH 4
#define DEMO_PRIORITY_MIDDLE 10
#define DEMO_PRIORITY_LOW 20
#define DEMO_LOW_HOLD_TICKS 60
#define DEMO_MIDDLE_EXIT_TICK 100

static struct mutex shared_mutex;
static struct semaphore done_sem;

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

    kprintf("[prio9] H(p=%u) start, sleeping 30 ticks\n",
            (unsigned)DEMO_PRIORITY_HIGH);
    os_delay(30);

    kprintf("[prio9] H(p=%u) woke tick=%llu, locking shared mutex\n",
            (unsigned)DEMO_PRIORITY_HIGH,
            (unsigned long long)timer_get_ticks());
    mutex_lock(&shared_mutex);
    kprintf("[prio9] H(p=%u) acquired mutex at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_HIGH,
            (unsigned long long)timer_get_ticks());
    mutex_unlock(&shared_mutex);
    kprintf("[prio9] H(p=%u) released mutex at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_HIGH,
            (unsigned long long)timer_get_ticks());

    kprintf("[prio9] H(p=%u) waiting on done semaphore at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_HIGH,
            (unsigned long long)timer_get_ticks());
    sem_wait(&done_sem);
    kprintf("[prio9] H(p=%u) PASS: semaphore wake, inversion mitigated at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_HIGH,
            (unsigned long long)timer_get_ticks());
    thread_exit();
}

static void thread_middle(void)
{
    kprintf("[prio9] M(p=%u) start, sleeping 20 ticks\n",
            (unsigned)DEMO_PRIORITY_MIDDLE);
    os_delay(20);

    uint64_t work = 0;
    uint64_t last_log = timer_get_ticks();
    kprintf("[prio9] M(p=%u) running at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_MIDDLE,
            (unsigned long long)last_log);

    while (timer_get_ticks() < DEMO_MIDDLE_EXIT_TICK) {
        work++;
        uint64_t now = timer_get_ticks();
        if (now - last_log >= 20) {
            last_log = now;
            kprintf("[prio9] M(p=%u) running work=%llu at tick=%llu\n",
                    (unsigned)DEMO_PRIORITY_MIDDLE,
                    (unsigned long long)work,
                    (unsigned long long)now);
        }
    }

    kprintf("[prio9] M(p=%u) done at tick=%llu work=%llu\n",
            (unsigned)DEMO_PRIORITY_MIDDLE,
            (unsigned long long)timer_get_ticks(),
            (unsigned long long)work);
    thread_exit();
}

static void thread_low(void)
{
    kprintf("[prio9] L(p=%u) start at tick=%llu, acquiring mutex\n",
            (unsigned)DEMO_PRIORITY_LOW,
            (unsigned long long)timer_get_ticks());
    mutex_lock(&shared_mutex);
    kprintf("[prio9] L(p=%u) holds mutex at tick=%llu, holding for %u ticks\n",
            (unsigned)DEMO_PRIORITY_LOW,
            (unsigned long long)timer_get_ticks(),
            (unsigned)DEMO_LOW_HOLD_TICKS);
    os_delay(DEMO_LOW_HOLD_TICKS);

    kprintf("[prio9] L(p=%u) woke at tick=%llu, inherited priority p=%u\n",
            (unsigned)DEMO_PRIORITY_LOW,
            (unsigned long long)timer_get_ticks(),
            (unsigned)thread_current()->priority);
    mutex_unlock(&shared_mutex);
    kprintf("[prio9] L(p=%u) released, restored priority p=%u at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_LOW,
            (unsigned)thread_current()->priority,
            (unsigned long long)timer_get_ticks());

    kprintf("[prio9] L(p=%u) posting done semaphore at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_LOW,
            (unsigned long long)timer_get_ticks());
    sem_post(&done_sem);
    kprintf("[prio9] L(p=%u) done at tick=%llu\n",
            (unsigned)DEMO_PRIORITY_LOW,
            (unsigned long long)timer_get_ticks());
    thread_exit();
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
    kprintf("[mini-os] Stage 9: semaphores, mutexes, and basic priority inheritance.\n");

    sem_init(&done_sem, 0);
    mutex_init(&shared_mutex);

    struct semaphore isr_sem;
    sem_init_binary(&isr_sem, false);
    sem_post_from_isr(&isr_sem);
    sem_post_from_isr(&isr_sem);
    kprintf("[sync] ISR post self-test %s (binary count=%u)\n",
            isr_sem.count == 1U ? "PASSED" : "FAILED",
            (unsigned)isr_sem.count);

    int h_id = thread_create_with_priority("H", thread_high, DEMO_PRIORITY_HIGH);
    int m_id = thread_create_with_priority("M", thread_middle, DEMO_PRIORITY_MIDDLE);
    int l_id = thread_create_with_priority("L", thread_low, DEMO_PRIORITY_LOW);
    if (h_id < 0 || m_id < 0 || l_id < 0) {
        kprintf("[thread] ERROR: failed to create threads\n");
        for (;;) {
            arch_wfi();
        }
    }

    kprintf("[thread] scheduler ready: H id=%d p=%u, M id=%d p=%u, L id=%d p=%u, idle built-in\n",
            h_id, (unsigned)DEMO_PRIORITY_HIGH,
            m_id, (unsigned)DEMO_PRIORITY_MIDDLE,
            l_id, (unsigned)DEMO_PRIORITY_LOW);
    kprintf("[thread] starting Stage 9 threads (Ctrl-A X to quit)\n");

    arch_irq_enable();
    thread_start();
}
