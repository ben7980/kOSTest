#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/cpu.h"
#include "arch/irq.h"
#include "arch/mmu.h"
#include "arch/trap.h"
#include "bsp/board.h"
#include "bsp/timer.h"
#include "bsp/uart.h"
#include "kernel/kprintf.h"
#include "kernel/msgq.h"
#include "kernel/pmm.h"
#include "kernel/sync.h"
#include "kernel/thread.h"

/*
 * mini-os 当前能力与性能概览（第 0~11 阶段）
 * mini-os current capabilities and performance overview (Stages 0-11)
 *
 * 运行环境与边界 / Runtime environment and boundaries
 * - AArch64 EL1h 裸机、单核、QEMU virt；C + 少量汇编，-ffreestanding，无 libc。
 *   AArch64 EL1h bare metal, single-core QEMU virt; C + small asm, -ffreestanding, no libc.
 * - 无用户态/系统调用、无 SMP；调度支持 32 级静态优先级；MMU 默认关闭，可通过
 *   MINI_OS_MMU_EXPERIMENT 构建选项启用 AArch64 恒等映射实验。
 *   No user mode/syscalls or SMP; 32 static scheduler priorities; MMU is off by default,
 *   with an opt-in AArch64 identity-map experiment via MINI_OS_MMU_EXPERIMENT.
 * - 当前演示选择“调度器 + 中断驱动命令行”路线；UART RX 由中断接收并投递消息队列。
 *   Demo follows the scheduler + interrupt-driven CLI path; UART RX feeds a message queue.
 *
 * 已具备的能力 / Implemented capabilities
 * - 启动：boot.S 设置 SP_EL1、清 bss；2 KiB 对齐异常向量表；GDB 远程调试符号。
 *   Boot: boot.S sets SP_EL1 and clears bss; 2 KiB aligned vector table; GDB symbols.
 * - 串口：PL011 UART0 115200 8N1；kprintf 轮询发送并支持常用格式；RX 中断经
 *   SPI1/INTID33，ISR 排空 FIFO 写入 64 字节消息队列，交互 shell 解析 help/ps/diag/ticks。
 *   UART: PL011 UART0 115200 8N1; kprintf polls TX; RX IRQ via SPI1/INTID33 drains
 *   FIFO into a 64-byte message queue; interactive shell handles help/ps/diag/ticks.
 * - 中断：GICv2 + Generic Timer PPI30（100 Hz）+ UART0 SPI1；IRQ 入口保存
 *   x0-x30/ELR/SPSR；arch_irq_save()/arch_irq_restore() 维护嵌套层数，阻塞接口
 *   拒绝关中断调用；IRQ 唤醒更高优先级线程时，EOI 后立即 thread_irq_preempt()。
 *   IRQ: GICv2 + Generic Timer PPI30 (100 Hz) + UART0 SPI1; IRQ entry saves
 *   x0-x30/ELR/SPSR; nested guards track depth and blocking APIs reject IRQ-off calls;
 *   if an IRQ wakes a higher-priority thread, thread_irq_preempt() switches after EOI.
 * - 内存：起始/大小/顶部预留由 BSP 的 BOARD_RAM_* 宏提供；4 KiB 页、位图 PMM；
 *   alloc/free 带范围、对齐、内核保留区和重复释放检查，启动时做 4 页自检。
 *   Memory: board RAM bounds come from BOARD_RAM_*; 4 KiB pages and bitmap PMM;
 *   alloc/free check range, alignment, reserved kernel area, and double-free; 4-page self-test.
 * - 线程：4 个 TCB = 1 个内建 idle + 最多 3 个用户线程，每个 16 KiB 独立内核栈；
 *   selftest/shell/worker 分工演示消息队列、UART 回调与后台心跳；READY/RUNNING/
 *   BLOCKED/FAULTED 状态机，32 级优先级抢占 + 同优先级 RR，并保留 thread_yield()；
 *   os_delay()/os_sleep() 按 tick 阻塞，高优先级线程到期后可立即抢占；新线程经
 *   trampoline 启动，退出后自动切到下一个最高优先级 READY 线程；无就绪线程时
 *   idle 执行 arch_wfi()，不忙等；每个栈底部保留 2 字 canary 与填充模式，tick/yield/
 *   reschedule 校验 canary 与 SP 范围，失败标记 FAULTED 并隔离且不再入队；
 *   thread_snapshot() 关 IRQ 复制元数据、run/tick 计数与栈水位/canary 状态供 ps/diag 使用；
 *   selftest 故意破坏 canary 验证告警与隔离，shell 继续运行。
 *   Threads: 4 TCBs = 1 built-in idle + up to 3 user threads, each with a 16 KiB stack;
 *   selftest/shell/worker demonstrate msgq, UART callback, and heartbeat; READY/RUNNING/
 *   BLOCKED/FAULTED state machine with 32-level priority preemption, same-priority RR, and
 *   thread_yield(); tick-based blocking delay/sleep allows immediate preemption on expiry;
 *   trampoline starts new threads and exit switches to the highest READY thread; idle runs
 *   arch_wfi() when nothing else is ready; each stack reserves a 2-word canary and fill
 *   pattern; tick/yield/reschedule checks canary and SP bounds, marks failures FAULTED and
 *   isolates them from re-enqueue; thread_snapshot() copies metadata, run/tick counters,
 *   stack watermark, and canary state with IRQ off for ps/diag; selftest deliberately
 *   corrupts its canary to verify the warning and isolation while shell stays alive.
 * - MMU：默认关闭；-DMINI_OS_MMU_EXPERIMENT=ON 构建安装 4 KiB 对齐静态 L1 恒等表，
 *   映射两个 1 GiB block：低 1 GiB 为 Attr1 Device-nGnRnE（PXN/UXN），0x40000000
 *   起始窗口为 Attr0 Normal WBWA inner-shareable；配置 MAIR/TCR/TTBR0/TTBR1，
 *   打开 SCTLR_EL1.M/C/I 并清 WXN；关闭时 arch_mmu_init() 为空操作。
 *   MMU: off by default; -DMINI_OS_MMU_EXPERIMENT=ON installs a 4 KiB-aligned static L1
 *   identity table mapping two 1 GiB blocks: low 1 GiB is Attr1 Device-nGnRnE (PXN/UXN)
 *   and the 0x40000000 window is Attr0 Normal WBWA inner-shareable; programs
 *   MAIR/TCR/TTBR0/TTBR1, enables SCTLR_EL1.M/C/I, clears WXN; arch_mmu_init() is a no-op
 *   when disabled.
 * - 同步：计数/二值信号量、互斥锁、优先级继承（保存 base_priority）；等待队列阻塞
 *   而非自旋；sem_post_from_isr() 只维护计数/唤醒就绪线程，不阻塞、不让位。
 *   Sync: counting/binary semaphores, mutexes, and base_priority priority inheritance;
 *   waiters block instead of spinning; sem_post_from_isr() only updates state/wakes a
 *   READY thread and never blocks or yields.
 * - 消息队列：调用者提供固定槽位环形存储，支持定长消息或指针；send/recv 支持
 *   非阻塞、有限 tick 超时、永久阻塞，ISR 发送不阻塞；等待者按优先级唤醒，超时后
 *   清理等待节点；UART RX 队列容量 64 项 x 1 字节。
 *   Msgq: caller-owned fixed-slot ring for fixed-size items or pointers; send/recv support
 *   no-wait, finite-tick timeout, and wait-forever, while ISR send never blocks; waiters
 *   wake by priority and remove themselves on timeout; UART RX queue holds 64 x 1-byte items.
 *
 * 调度与性能 / Scheduling and performance
 * - tick=10 ms，同优先级时间片 25 tick=250 ms；每 tick 先校验当前线程 canary 与 SP，
 *   再检查阻塞链表到期项；ready_enqueue() 在发现更高优先级线程时设置 need_resched；
 *   普通调度在下一 tick 抢占，UART IRQ 唤醒时在 EOI 后立即 thread_irq_preempt()。
 *   tick=10 ms, same-priority timeslice is 25 ticks=250 ms; each tick checks the current
 *   canary and SP before expiring blocking delays and msgq wait timeouts; ready_enqueue()
 *   sets need_resched for a higher-priority thread, picked at the next tick, while UART IRQ
 *   wakeups switch right after EOI.
 * - 就绪队列为 32 条环形队列 + 32 位 bitmap；ready_dequeue_highest() 用 ctz
 *   选择最高优先级，分发 O(1)；优先级变化时 ready_remove() 只扫描受影响队列
 *   （最多 4 个 TCB）并重新入队；同步/消息队列等待链表同样最多扫描 4 个 TCB。
 *   Ready queues are 32 rings plus a 32-bit bitmap; ready_dequeue_highest() uses ctz
 *   for O(1) dispatch; priority changes scan only the affected queue (<=4 TCBs) to remove
 *   and re-enqueue; sync/msgq wait lists likewise scan at most 4 TCBs.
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
 * - 默认构建内核镜像结束约 0x40028290（~161 KiB）；PMM 可用 32512 页，启动后
 *   空闲 32471 页（约 126.8 MiB）；线程栈静态占 4 x 16 KiB = 64 KiB，UART RX
 *   队列静态缓冲 64 B。启用 MMU 实验后多出 4 KiB 对齐 L1 表与相关代码，观测为
 *   镜像结束约 0x4002a730（~170 KiB）、空闲 32469 页；数值随构建选项变化。
 *   Default image ends near 0x40028290 (~161 KiB); PMM has 32512 usable pages and
 *   32471 free after boot (~126.8 MiB); static thread stacks use 4 x 16 KiB = 64 KiB
 *   and the UART RX queue buffer uses 64 B. The MMU experiment adds a 4 KiB-aligned L1
 *   table and code, observed ending near 0x4002a730 (~170 KiB) with 32469 free pages;
 *   values vary with build options.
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
#define SHELL_LINE_MAX 64U
#define UART_RX_QUEUE_CAPACITY 64U
#define PRIORITY_SELFTEST 1U
#define PRIORITY_SHELL 8U
#define PRIORITY_WORKER 24U
#define WORKER_PERIOD_TICKS 500U

static uint8_t uart_rx_storage[UART_RX_QUEUE_CAPACITY];
static struct msgq uart_rx_queue;
static struct semaphore boot_test_done;
static volatile uint64_t worker_heartbeat;
static volatile uint64_t uart_rx_dropped;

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

static bool msgq_boot_selftest(void)
{
    uint32_t storage[3];
    struct msgq q;
    uint32_t a = 0x1111U;
    uint32_t b = 0x2222U;
    uint32_t c = 0x3333U;
    uint32_t d = 0x4444U;
    uint32_t out = 0;

    bool ok = msgq_init(&q, storage, sizeof(uint32_t), 3U);
    ok = ok && msgq_send(&q, &a, MSGQ_NO_WAIT);
    ok = ok && msgq_send(&q, &b, MSGQ_NO_WAIT);
    ok = ok && msgq_send(&q, &c, MSGQ_NO_WAIT);
    ok = ok && !msgq_send(&q, &d, MSGQ_NO_WAIT);
    ok = ok && msgq_recv(&q, &out, MSGQ_NO_WAIT) && out == a;
    ok = ok && msgq_recv(&q, &out, MSGQ_NO_WAIT) && out == b;
    ok = ok && msgq_recv(&q, &out, MSGQ_NO_WAIT) && out == c;
    ok = ok && !msgq_recv(&q, &out, MSGQ_NO_WAIT);

    uintptr_t ptr_storage[2];
    struct msgq ptr_queue;
    uint32_t target = 0xABCDU;
    void *got = NULL;
    ok = ok && msgq_init(&ptr_queue, ptr_storage, sizeof(void *), 2U);
    ok = ok && msgq_send_ptr(&ptr_queue, &target, MSGQ_NO_WAIT);
    ok = ok && msgq_send_ptr(&ptr_queue, NULL, MSGQ_NO_WAIT);
    ok = ok && !msgq_send_ptr(&ptr_queue, &target, MSGQ_NO_WAIT);
    ok = ok && msgq_recv_ptr(&ptr_queue, &got, MSGQ_NO_WAIT) && got == &target;
    ok = ok && msgq_recv_ptr(&ptr_queue, &got, MSGQ_NO_WAIT) && got == NULL;
    return ok;
}

static void thread_msgq_test(void)
{
    bool irq_ok = irq_nesting_selftest();

    uint32_t storage[1];
    struct msgq q;
    uint32_t in = 0x5A5A1234U;
    uint32_t out = 0;
    bool init_ok = msgq_init(&q, storage, sizeof(uint32_t), 1U);

    uint64_t t0 = timer_get_ticks();
    bool empty_timeout = !msgq_recv(&q, &out, 2U);
    uint64_t empty_elapsed = timer_get_ticks() - t0;

    bool filled = msgq_send(&q, &in, MSGQ_NO_WAIT);
    t0 = timer_get_ticks();
    bool full_timeout = !msgq_send(&q, &in, 2U);
    uint64_t full_elapsed = timer_get_ticks() - t0;

    bool got = msgq_recv(&q, &out, MSGQ_NO_WAIT) && out == in;
    bool ok = irq_ok && init_ok && empty_timeout && empty_elapsed >= 2U &&
              filled && full_timeout && full_elapsed >= 2U && got;

    kprintf("[msgq] blocking timeout self-test %s (recv=%llu ticks, send=%llu ticks)\n",
            ok ? "PASSED" : "FAILED",
            (unsigned long long)empty_elapsed,
            (unsigned long long)full_elapsed);
    kprintf("[stack] selftest: corrupting canary to simulate stack overflow; expect FAULTED isolation\n");
    sem_post(&boot_test_done);
    thread_stack_corrupt_canary();
    thread_yield();
    kprintf("[stack] ERROR: corrupted selftest thread resumed\n");
    thread_exit();
}

static void uart_rx_callback(uint8_t byte)
{
    if (!msgq_send_from_isr(&uart_rx_queue, &byte)) {
        uart_rx_dropped++;
    }
}

static size_t text_len(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static bool text_eq(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static const char *state_name(enum thread_state state)
{
    switch (state) {
    case THREAD_UNUSED:
        return "UNUSED";
    case THREAD_READY:
        return "READY";
    case THREAD_RUNNING:
        return "RUNNING";
    case THREAD_BLOCKED:
        return "BLOCKED";
    case THREAD_FAULTED:
        return "FAULTED";
    default:
        return "?";
    }
}

static void shell_prompt(void)
{
    kprintf("[shell] > ");
}

static void shell_exec(char *line)
{
    char *cmd = line;
    while (*cmd == ' ' || *cmd == '\t') {
        cmd++;
    }

    char *end = cmd + text_len(cmd);
    while (end > cmd && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    *end = '\0';

    if (*cmd == '\0') {
        return;
    }

    if (text_eq(cmd, "help")) {
        kprintf("[shell] commands: help, ps, diag, ticks\n");
        return;
    }

    if (text_eq(cmd, "ps")) {
        struct thread_info infos[MAX_THREADS];
        int count = thread_snapshot(infos, MAX_THREADS);
        kprintf("ID  NAME       PRI BASE STATE\n");
        for (int i = 0; i < count; i++) {
            kprintf("%llu  %-10s %3u %4u %s\n",
                    (unsigned long long)infos[i].id,
                    infos[i].name != NULL ? infos[i].name : "?",
                    (unsigned)infos[i].priority,
                    (unsigned)infos[i].base_priority,
                    state_name(infos[i].state));
        }
        kprintf("[shell] %d thread(s)\n", count);
        return;
    }

    if (text_eq(cmd, "diag")) {
        kprintf("[diag] mmu_enabled=%s\n",
                arch_mmu_enabled() ? "true" : "false");
        thread_diag_print();
        return;
    }

    if (text_eq(cmd, "ticks")) {
        uint64_t ticks = timer_get_ticks();
        uint64_t hz = timer_hz();
        uint64_t uptime_ms = hz != 0 ? ticks * 1000ULL / hz : 0;
        kprintf("[shell] ticks=%llu hz=%llu uptime_ms=%llu heartbeat=%llu rx_dropped=%llu\n",
                (unsigned long long)ticks,
                (unsigned long long)hz,
                (unsigned long long)uptime_ms,
                (unsigned long long)worker_heartbeat,
                (unsigned long long)uart_rx_dropped);
        return;
    }

    kprintf("[shell] unknown command: %s (type 'help')\n", cmd);
}

static void thread_shell(void)
{
    sem_wait(&boot_test_done);
    kprintf("[shell] Stage 11 shell ready (help, ps, diag, ticks)\n");
    shell_prompt();

    char line[SHELL_LINE_MAX];
    size_t len = 0;
    bool swallow_lf = false;

    for (;;) {
        uint8_t ch = 0;
        if (!msgq_recv(&uart_rx_queue, &ch, MSGQ_WAIT_FOREVER)) {
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            if (ch == '\n' && swallow_lf) {
                swallow_lf = false;
                continue;
            }
            swallow_lf = (ch == '\r');
            uart_putc('\r');
            uart_putc('\n');
            if (len > 0) {
                line[len] = '\0';
                shell_exec(line);
                len = 0;
            }
            shell_prompt();
            continue;
        }

        swallow_lf = false;
        if (ch == '\b' || ch == 0x7FU) {
            if (len > 0) {
                len--;
                uart_putc('\b');
                uart_putc(' ');
                uart_putc('\b');
            }
            continue;
        }
        if (ch < 0x20U || ch > 0x7EU) {
            continue;
        }
        if (len + 1U < sizeof(line)) {
            line[len++] = (char)ch;
            uart_putc((char)ch);
        }
    }
}

static void thread_worker(void)
{
    for (;;) {
        worker_heartbeat++;
        os_delay(WORKER_PERIOD_TICKS);
    }
}

void kmain(void)
{
    arch_trap_init();
    board_init();
    pmm_init();
    arch_mmu_init();
    thread_init();

    kprintf("\n");
    kprintf("[mini-os] Hello OS!\n");
    kprintf("[mmu] identity-map experiment %s: Normal=Attr0 WBWA inner-shareable, Device=Attr1 nGnRnE\n",
            arch_mmu_enabled() ? "ENABLED" : "disabled");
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
    kprintf("[mini-os] Stage 10: UART RX IRQ, message queues, and interrupt-driven shell.\n");
    kprintf("[mini-os] Stage 11: stack canary guards, diagnostics, and MMU attribute hook.\n");

    sem_init(&boot_test_done, 0);
    bool uart_q_ok = msgq_init(&uart_rx_queue, uart_rx_storage,
                               sizeof(uint8_t), UART_RX_QUEUE_CAPACITY);
    bool msgq_ok = msgq_boot_selftest();
    kprintf("[msgq] ring/pointer self-test %s\n",
            uart_q_ok && msgq_ok ? "PASSED" : "FAILED");

    struct semaphore isr_sem;
    sem_init_binary(&isr_sem, false);
    sem_post_from_isr(&isr_sem);
    sem_post_from_isr(&isr_sem);
    kprintf("[sync] ISR post self-test %s (binary count=%u)\n",
            isr_sem.count == 1U ? "PASSED" : "FAILED",
            (unsigned)isr_sem.count);

    int test_id = thread_create_with_priority("selftest", thread_msgq_test, PRIORITY_SELFTEST);
    int shell_id = thread_create_with_priority("shell", thread_shell, PRIORITY_SHELL);
    int worker_id = thread_create_with_priority("worker", thread_worker, PRIORITY_WORKER);
    if (!uart_q_ok || !msgq_ok || test_id < 0 || shell_id < 0 || worker_id < 0) {
        kprintf("[thread] ERROR: Stage 11 initialization failed\n");
        for (;;) {
            arch_wfi();
        }
    }

    kprintf("[thread] scheduler ready: selftest id=%d p=%u, shell id=%d p=%u, worker id=%d p=%u, idle built-in\n",
            test_id, (unsigned)PRIORITY_SELFTEST,
            shell_id, (unsigned)PRIORITY_SHELL,
            worker_id, (unsigned)PRIORITY_WORKER);
    kprintf("[thread] stack guard: %u canary words, usable=%lu B; checks on tick/yield/reschedule\n",
            (unsigned)THREAD_STACK_GUARD_WORDS,
            (unsigned long)THREAD_STACK_USABLE_BYTES);

    uart_set_rx_callback(uart_rx_callback);
    uart_enable_rx_irq();
    kprintf("[uart] PL011 RX IRQ %u enabled; RX queue capacity %u\n",
            (unsigned)IRQ_UART0, (unsigned)UART_RX_QUEUE_CAPACITY);
    kprintf("[thread] starting Stage 11 shell (Ctrl-A X to quit)\n");

    arch_irq_enable();
    thread_start();
}
