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
#include "kernel/event.h"
#include "kernel/kprintf.h"
#include "kernel/mailbox.h"
#include "kernel/msgq.h"
#include "kernel/pmm.h"
#include "kernel/sync.h"
#include "kernel/thread.h"
#include "kernel/timer.h"

/*
 * mini-os 当前能力与性能概览（第 0~12 阶段）
 * mini-os current capabilities and performance overview (Stages 0-12)
 *
 * 运行环境与边界 / Runtime environment and boundaries
 * - AArch64 EL1h 裸机、单核、QEMU virt；C + 少量汇编，-ffreestanding，无 libc。
 *   AArch64 EL1h bare metal, single-core QEMU virt; C + small asm, -ffreestanding, no libc.
 * - 无用户态/系统调用、无 SMP；调度支持 32 级静态优先级；MMU 默认关闭，可通过
 *   MINI_OS_MMU_EXPERIMENT 构建选项启用 AArch64 恒等映射实验。
 *   No user mode/syscalls or SMP; 32 static scheduler priorities; MMU is off by default,
 *   with an opt-in AArch64 identity-map experiment via MINI_OS_MMU_EXPERIMENT.
 * - 当前演示选择“调度器 + 中断驱动命令行 + IPC”路线；UART RX 由中断接收并投递消息
 *   队列，另提供软件定时器、事件标志组和单槽邮箱。
 *   Demo follows the scheduler + interrupt-driven CLI + IPC path; UART RX feeds a message
 *   queue, alongside software timers, event flag groups, and single-slot mailboxes.
 *
 * 已具备的能力 / Implemented capabilities
 * - 启动：boot.S 设置 SP_EL1、清 bss；2 KiB 对齐异常向量表；GDB 远程调试符号。
 *   Boot: boot.S sets SP_EL1 and clears bss; 2 KiB aligned vector table; GDB symbols.
 * - 串口：PL011 UART0 115200 8N1；kprintf 轮询发送并支持常用格式；RX 中断经
 *   SPI1/INTID33，ISR 排空 FIFO 写入 64 字节消息队列，交互 shell 解析
 *   help/ps/diag/timers/ticks。
 *   UART: PL011 UART0 115200 8N1; kprintf polls TX; RX IRQ via SPI1/INTID33 drains
 *   FIFO into a 64-byte message queue; interactive shell handles help/ps/diag/timers/ticks.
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
 * - 线程：7 个 TCB = 1 个内建 idle + 最多 6 个用户线程，每个 16 KiB 独立内核栈；
 *   selftest/shell/worker/timer service/evt_high/evt_low 分工演示消息队列、IPC、UART
 *   回调与后台心跳；READY/RUNNING/BLOCKED/FAULTED 状态机，32 级优先级抢占 + 同优先级
 *   RR，并保留 thread_yield()；os_delay()/os_sleep() 按 tick 阻塞，高优先级线程到期后
 *   可立即抢占；新线程经 trampoline 启动，退出后自动切到下一个最高优先级 READY 线程；
 *   无就绪线程时 idle 执行 arch_wfi()，不忙等；每个栈底部保留 2 字 canary 与填充模式，
 *   tick/yield/reschedule 校验 canary 与 SP 范围，失败标记 FAULTED 并隔离且不再入队；
 *   thread_snapshot() 关 IRQ 复制元数据、run/tick 计数与栈水位/canary 状态供 ps/diag 使用；
 *   selftest 故意破坏 canary 验证告警与隔离，shell 继续运行。
 *   Threads: 7 TCBs = 1 built-in idle + up to 6 user threads, each with a 16 KiB stack;
 *   selftest/shell/worker/timer service/evt_high/evt_low demonstrate msgq, IPC, UART
 *   callback, and heartbeat; READY/RUNNING/BLOCKED/FAULTED state machine with 32-level
 *   priority preemption, same-priority RR, and thread_yield(); tick-based blocking
 *   delay/sleep allows immediate preemption on expiry; trampoline starts new threads and
 *   exit switches to the highest READY thread; idle runs arch_wfi() when nothing else is
 *   ready; each stack reserves a 2-word canary and fill pattern; tick/yield/reschedule
 *   checks canary and SP bounds, marks failures FAULTED and isolates them from re-enqueue;
 *   thread_snapshot() copies metadata, run/tick counters, stack watermark, and canary state
 *   with IRQ off for ps/diag; selftest deliberately corrupts its canary to verify the
 *   warning and isolation while shell stays alive.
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
 * - 软件定时器：8 槽、deadline 升序链表（同 deadline FIFO）；delay>0，period=0 单次、
 *   >0 周期且从当前 tick 重新装载、不补发；SOFTIRQ 回调在 timer IRQ EOI 后、thread_tick()
 *   前内联执行（IRQ 关闭，必须短小/不可阻塞），THREAD 回调进入 16 项 job 环由 timer
 *   service 线程执行（可阻塞，受调度延迟影响）；start/stop 递增 generation 丢弃陈旧
 *   job 并统计 dropped/stale。QEMU 仅验证 tick 级逻辑与精度，亚毫秒抖动需真机实测。
 *   Soft timers: 8 slots on a deadline-sorted list (FIFO ties); delay>0, period=0 one-shot,
 *   >0 periodic re-armed from current tick without catch-up; SOFTIRQ callbacks run inline
 *   after timer IRQ EOI and before thread_tick() with IRQs masked (must be short/non-blocking),
 *   THREAD callbacks enter a 16-entry job ring served by the timer service thread (blocking
 *   allowed, scheduler latency applies); start/stop bump generation to discard stale jobs
 *   with dropped/stale counters. QEMU validates tick-level logic/precision only; sub-tick
 *   jitter needs real-hardware measurement.
 * - 事件标志组：32 位 sticky flags；wait 支持 wait-any/wait-all、有限/永久超时和可选
 *   clear-on-exit（仅清本次匹配位）；等待记录在等待线程栈上，按优先级唤醒所有已满足
 *   等待者；ISR 版本只更新状态/唤醒 READY 线程，不让位。
 *   Event flags: 32 sticky bits; wait supports any/all, finite/forever timeouts, and
 *   optional clear-on-exit of matched bits only; waiter records live on waiter stacks and
 *   all satisfied waiters wake in priority order; ISR set only updates state/wakes READY
 *   threads and never yields.
 * - 邮箱：调用者提供单槽存储，支持定长数据或指针；send/recv 支持非阻塞、有限 tick
 *   超时、永久阻塞，ISR 版本非阻塞并延迟调度；等待者按优先级唤醒。
 *   Mailbox: caller-owned single slot for fixed bytes or pointers; send/recv support
 *   no-wait, finite-tick timeout, and wait-forever; ISR variants are non-blocking and defer
 *   scheduling; waiters wake by priority.
 *
 * 调度与性能 / Scheduling and performance
 * - tick=10 ms，同优先级时间片 25 tick=250 ms；每 tick 在 EOI 后先处理到期软件定时器，
 *   再校验当前线程 canary 与 SP、检查阻塞链表到期项；ready_enqueue() 在发现更高优先级
 *   线程时设置 need_resched；普通调度在下一 tick 抢占，UART IRQ 唤醒时在 EOI 后立即
 *   thread_irq_preempt()。
 *   tick=10 ms, same-priority timeslice is 25 ticks=250 ms; each tick services due soft
 *   timers after EOI, then checks the current canary/SP and expires blocking delays and
 *   msgq wait timeouts; ready_enqueue() sets need_resched for a higher-priority thread,
 *   picked at the next tick, while UART IRQ wakeups switch right after EOI.
 * - 就绪队列为 32 条环形队列 + 32 位 bitmap；ready_dequeue_highest() 用 ctz
 *   选择最高优先级，分发 O(1)；优先级变化时 ready_remove() 只扫描受影响队列
 *   （最多 7 个 TCB）并重新入队；同步/消息队列/邮箱/事件等待链表同样最多扫描 7 个 TCB。
 *   Ready queues are 32 rings plus a 32-bit bitmap; ready_dequeue_highest() uses ctz
 *   for O(1) dispatch; priority changes scan only the affected queue (<=7 TCBs) to remove
 *   and re-enqueue; sync/msgq/mailbox/event wait lists likewise scan at most 7 TCBs.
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
 * - 默认构建内核镜像结束约 0x400383f0（~225 KiB）；PMM 可用 32512 页，启动后
 *   空闲 32455 页（约 126.8 MiB）；线程栈静态占 7 x 16 KiB = 112 KiB，UART RX
 *   队列静态缓冲 64 B。启用 MMU 实验后多出 4 KiB 对齐 L1 表与相关代码，观测为
 *   镜像结束约 0x4003b060（~236 KiB）、空闲 32452 页；数值随构建选项变化。
 *   Default image ends near 0x400383f0 (~225 KiB); PMM has 32512 usable pages and
 *   32455 free after boot (~126.8 MiB); static thread stacks use 7 x 16 KiB = 112 KiB
 *   and the UART RX queue buffer uses 64 B. The MMU experiment adds a 4 KiB-aligned L1
 *   table and code, observed ending near 0x4003b060 (~236 KiB) with 32452 free pages;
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
#define PRIORITY_TIMER_SERVICE 16U
#define PRIORITY_EVT_HIGH 18U
#define PRIORITY_EVT_LOW 20U
#define PRIORITY_WORKER 24U
#define WORKER_PERIOD_TICKS 500U

#define STAGE12_TRACE_BIT (1U << 0)
#define STAGE12_TRACE_DONE_HIGH (1U << 1)
#define STAGE12_TRACE_DONE_LOW (1U << 2)
#define STAGE12_TRACE_MASK (STAGE12_TRACE_DONE_HIGH | STAGE12_TRACE_DONE_LOW)
#define STAGE12_PARK_BIT (1U << 0)

static uint8_t uart_rx_storage[UART_RX_QUEUE_CAPACITY];
static struct msgq uart_rx_queue;
static struct semaphore boot_test_done;
static volatile uint64_t worker_heartbeat;
static volatile uint64_t uart_rx_dropped;

static struct event_group stage12_evt_trace;
static struct event_group stage12_evt_done;
static struct event_group stage12_evt_park;
static volatile uint32_t stage12_trace_count;
static volatile uint32_t stage12_trace_order[2];
static struct mailbox stage12_mailbox;
static uint32_t stage12_mailbox_storage;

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

static const char *stage12_context_name(enum soft_timer_context context)
{
    switch (context) {
    case SOFT_TIMER_CTX_SOFTIRQ:
        return "softirq";
    case SOFT_TIMER_CTX_THREAD:
        return "thread";
    default:
        return "none";
    }
}

static bool stage12_runtime_init(void)
{
    event_group_init(&stage12_evt_trace);
    event_group_init(&stage12_evt_done);
    event_group_init(&stage12_evt_park);
    stage12_trace_count = 0;
    stage12_trace_order[0] = 0;
    stage12_trace_order[1] = 0;
    return mailbox_init(&stage12_mailbox, &stage12_mailbox_storage,
                        sizeof(stage12_mailbox_storage));
}

static void stage12_event_helper(uint32_t tag, uint32_t done_bit)
{
    uint32_t bits = 0;

    if (event_group_wait(&stage12_evt_trace, STAGE12_TRACE_BIT, false, false,
                         EVENT_WAIT_FOREVER, &bits)) {
        uint32_t index = stage12_trace_count;
        if (index < 2U) {
            stage12_trace_order[index] = tag;
        }
        stage12_trace_count = index + 1U;
        event_group_set_from_isr(&stage12_evt_done, done_bit);
    }

    for (;;) {
        if (!event_group_wait(&stage12_evt_park, STAGE12_PARK_BIT, true, false,
                              EVENT_WAIT_FOREVER, &bits)) {
            os_delay(1U);
        }
    }
}

static void thread_evt_high(void)
{
    stage12_event_helper(1U, STAGE12_TRACE_DONE_HIGH);
}

static void thread_evt_low(void)
{
    stage12_event_helper(2U, STAGE12_TRACE_DONE_LOW);
}

struct stage12_timer_flag_ctx {
    struct event_group *group;
    uint32_t bit;
    uint32_t fired;
    enum soft_timer_context observed;
    bool irq_enabled;
};

static void stage12_timer_flag_cb(void *arg)
{
    struct stage12_timer_flag_ctx *ctx = (struct stage12_timer_flag_ctx *)arg;

    ctx->fired++;
    ctx->observed = soft_timer_callback_context();
    ctx->irq_enabled = arch_irq_enabled();
    event_group_set_from_isr(ctx->group, ctx->bit);
}

struct stage12_order_log {
    uint32_t order[4];
    uint32_t count;
    struct event_group *done;
};

struct stage12_order_item {
    struct stage12_order_log *log;
    uint32_t index;
    uint32_t bit;
};

static void stage12_order_cb(void *arg)
{
    struct stage12_order_item *item = (struct stage12_order_item *)arg;
    struct stage12_order_log *log = item->log;

    if (log->count < 4U) {
        log->order[log->count] = item->index;
    }
    log->count++;
    event_group_set_from_isr(log->done, item->bit);
}

struct stage12_periodic_ctx {
    struct event_group *done;
    uint32_t bit;
    uint32_t fired;
    uint64_t last_tick;
    enum soft_timer_context observed;
    bool irq_enabled;
    bool has_thread;
};

static void stage12_periodic_cb(void *arg)
{
    struct stage12_periodic_ctx *ctx = (struct stage12_periodic_ctx *)arg;

    ctx->fired++;
    ctx->last_tick = timer_get_ticks();
    ctx->observed = soft_timer_callback_context();
    ctx->irq_enabled = arch_irq_enabled();
    ctx->has_thread = thread_current() != NULL;
    event_group_set_from_isr(ctx->done, ctx->bit);
}

static volatile uint32_t stage12_cancel_callbacks;

static void stage12_cancel_cb(void *arg)
{
    (void)arg;
    stage12_cancel_callbacks++;
}

struct stage12_mailbox_isr_ctx {
    struct mailbox *mailbox;
    uint32_t value;
    uint32_t received;
    uint32_t fired;
    enum soft_timer_context observed;
    bool irq_enabled;
    bool ok;
};

static void stage12_mailbox_send_isr_cb(void *arg)
{
    struct stage12_mailbox_isr_ctx *ctx = (struct stage12_mailbox_isr_ctx *)arg;

    ctx->fired++;
    ctx->observed = soft_timer_callback_context();
    ctx->irq_enabled = arch_irq_enabled();
    ctx->ok = mailbox_send_from_isr(ctx->mailbox, &ctx->value);
}

static void stage12_mailbox_recv_isr_cb(void *arg)
{
    struct stage12_mailbox_isr_ctx *ctx = (struct stage12_mailbox_isr_ctx *)arg;

    ctx->fired++;
    ctx->observed = soft_timer_callback_context();
    ctx->irq_enabled = arch_irq_enabled();
    ctx->ok = mailbox_recv_from_isr(ctx->mailbox, &ctx->received);
}

static bool stage12_timer_selftest(void)
{
    bool ok = true;

    struct event_group one_evt;
    event_group_init(&one_evt);
    struct stage12_timer_flag_ctx one_ctx = {
        .group = &one_evt,
        .bit = 1U,
        .fired = 0,
        .observed = SOFT_TIMER_CTX_NONE,
        .irq_enabled = true,
    };
    int one_id = soft_timer_create("one_sw", stage12_timer_flag_cb, &one_ctx,
                                   SOFT_TIMER_CTX_SOFTIRQ);
    uint64_t t0 = timer_get_ticks();
    bool one_ok = one_id != SOFT_TIMER_ID_INVALID &&
                  soft_timer_start(one_id, 4U, 0U);
    uint32_t bits = 0;
    one_ok = one_ok && event_group_wait(&one_evt, 1U, true, true, 20U, &bits) &&
             bits == 1U;
    uint64_t one_elapsed = timer_get_ticks() - t0;
    one_ok = one_ok && one_elapsed >= 4U && one_ctx.fired == 1U &&
             one_ctx.observed == SOFT_TIMER_CTX_SOFTIRQ && !one_ctx.irq_enabled &&
             event_group_get(&one_evt) == 0;
    if (one_id != SOFT_TIMER_ID_INVALID) {
        soft_timer_stop(one_id);
    }
    kprintf("[timer] one-shot softirq self-test %s (elapsed=%llu ticks, ctx=%s, irq=%s, fired=%u)\n",
            one_ok ? "PASSED" : "FAILED",
            (unsigned long long)one_elapsed,
            stage12_context_name(one_ctx.observed),
            one_ctx.irq_enabled ? "enabled" : "disabled",
            (unsigned)one_ctx.fired);
    ok = ok && one_ok;

    struct event_group order_done;
    event_group_init(&order_done);
    struct stage12_order_log log = {
        .order = { 0, 0, 0, 0 },
        .count = 0,
        .done = &order_done,
    };
    struct stage12_order_item item_a = { .log = &log, .index = 1U, .bit = 1U };
    struct stage12_order_item item_b = { .log = &log, .index = 2U, .bit = 2U };
    int order_a = soft_timer_create("order_a", stage12_order_cb, &item_a,
                                    SOFT_TIMER_CTX_SOFTIRQ);
    int order_b = soft_timer_create("order_b", stage12_order_cb, &item_b,
                                    SOFT_TIMER_CTX_SOFTIRQ);
    bool order_ok = order_a != SOFT_TIMER_ID_INVALID &&
                    order_b != SOFT_TIMER_ID_INVALID;
    t0 = timer_get_ticks();
    if (order_ok) {
        irq_state_t state = irq_save();
        order_ok = soft_timer_start(order_a, 5U, 0U) &&
                   soft_timer_start(order_b, 5U, 0U);
        irq_restore(state);
    }
    bits = 0;
    order_ok = order_ok && event_group_wait(&order_done, 3U, true, true, 25U, &bits) &&
               bits == 3U;
    uint64_t order_elapsed = timer_get_ticks() - t0;
    order_ok = order_ok && order_elapsed >= 5U && log.count == 2U &&
               log.order[0] == 1U && log.order[1] == 2U;
    if (order_a != SOFT_TIMER_ID_INVALID) {
        soft_timer_stop(order_a);
    }
    if (order_b != SOFT_TIMER_ID_INVALID) {
        soft_timer_stop(order_b);
    }
    kprintf("[timer] same-deadline FIFO self-test %s (elapsed=%llu ticks, order=%u,%u, count=%u)\n",
            order_ok ? "PASSED" : "FAILED",
            (unsigned long long)order_elapsed,
            (unsigned)log.order[0], (unsigned)log.order[1], (unsigned)log.count);
    ok = ok && order_ok;

    struct event_group periodic_evt;
    event_group_init(&periodic_evt);
    struct stage12_periodic_ctx pctx = {
        .done = &periodic_evt,
        .bit = 1U,
        .fired = 0,
        .last_tick = 0,
        .observed = SOFT_TIMER_CTX_NONE,
        .irq_enabled = false,
        .has_thread = false,
    };
    int periodic_id = soft_timer_create("periodic_th", stage12_periodic_cb, &pctx,
                                        SOFT_TIMER_CTX_THREAD);
    t0 = timer_get_ticks();
    bool periodic_ok = periodic_id != SOFT_TIMER_ID_INVALID &&
                       soft_timer_start(periodic_id, 2U, 3U);
    bits = 0;
    bool periodic_first = periodic_ok &&
                          event_group_wait(&periodic_evt, 1U, true, true, 20U, &bits) &&
                          bits == 1U;
    uint64_t periodic_first_elapsed = timer_get_ticks() - t0;
    if (periodic_ok) {
        periodic_ok = periodic_first && periodic_first_elapsed >= 2U &&
                      pctx.fired == 1U && pctx.observed == SOFT_TIMER_CTX_THREAD &&
                      pctx.irq_enabled && pctx.has_thread;
    }

    uint64_t first_fire_tick = pctx.last_tick;
    t0 = timer_get_ticks();
    bool period_set = periodic_ok && soft_timer_set_period(periodic_id, 6U);
    bits = 0;
    bool periodic_second = period_set &&
                           event_group_wait(&periodic_evt, 1U, true, true, 25U, &bits) &&
                           bits == 1U;
    uint64_t periodic_second_elapsed = timer_get_ticks() - t0;
    periodic_ok = periodic_ok && periodic_second && periodic_second_elapsed >= 6U &&
                  pctx.fired == 2U && pctx.last_tick >= first_fire_tick + 6U;

    uint32_t fired_before_stop = pctx.fired;
    bool stopped = periodic_ok && soft_timer_stop(periodic_id);
    uint64_t stop_tick = timer_get_ticks();
    if (periodic_id != SOFT_TIMER_ID_INVALID) {
        os_delay(10U);
    }
    periodic_ok = periodic_ok && stopped && pctx.fired == fired_before_stop &&
                  timer_get_ticks() >= stop_tick + 10U;
    kprintf("[timer] periodic thread/set_period/stop self-test %s (first=%llu, second=%llu ticks, fired=%u, ctx=%s)\n",
            periodic_ok ? "PASSED" : "FAILED",
            (unsigned long long)periodic_first_elapsed,
            (unsigned long long)periodic_second_elapsed,
            (unsigned)pctx.fired,
            stage12_context_name(pctx.observed));
    ok = ok && periodic_ok;

    stage12_cancel_callbacks = 0;
    int cancel_id = soft_timer_create("cancel_job", stage12_cancel_cb, NULL,
                                      SOFT_TIMER_CTX_THREAD);
    bool cancel_ok = cancel_id != SOFT_TIMER_ID_INVALID;
    if (cancel_ok) {
        irq_state_t state = irq_save();
        cancel_ok = soft_timer_start(cancel_id, 2U, 0U);
        uint64_t cancel_start = timer_get_ticks();
        irq_restore(state);
        while (cancel_ok && timer_get_ticks() < cancel_start + 3U) {
        }
        cancel_ok = cancel_ok && soft_timer_stop(cancel_id);
        os_delay(2U);
        cancel_ok = cancel_ok && stage12_cancel_callbacks == 0;
    }
    kprintf("[timer] generation-cancel queued thread job self-test %s (callbacks=%u)\n",
            cancel_ok ? "PASSED" : "FAILED",
            (unsigned)stage12_cancel_callbacks);
    ok = ok && cancel_ok;

    return ok;
}

static bool stage12_event_selftest(void)
{
    struct event_group group;
    event_group_init(&group);
    uint32_t bits = 0;
    bool ok = !event_group_wait(&group, 1U, false, false, EVENT_NO_WAIT, &bits);

    uint32_t flags = event_group_set(&group, 0x7U);
    bool any_ok = flags == 0x7U &&
                  event_group_wait(&group, 0x6U, false, true, EVENT_NO_WAIT, &bits) &&
                  bits == 0x6U && event_group_get(&group) == 0x1U;

    event_group_clear(&group, ~0U);
    event_group_set(&group, 0x5U);
    uint64_t t0 = timer_get_ticks();
    bits = 0;
    bool all_timeout = !event_group_wait(&group, 0x7U, true, true, 2U, &bits);
    uint64_t timeout_elapsed = timer_get_ticks() - t0;
    bool timeout_ok = all_timeout && timeout_elapsed >= 2U && bits == 0 &&
                      event_group_get(&group) == 0x5U;

    bits = 0;
    bool all_ok = event_group_wait(&group, 0x5U, true, true, EVENT_NO_WAIT, &bits) &&
                  bits == 0x5U && event_group_get(&group) == 0;

    event_group_clear(&stage12_evt_trace, ~0U);
    event_group_clear(&stage12_evt_done, ~0U);
    stage12_trace_count = 0;
    stage12_trace_order[0] = 0;
    stage12_trace_order[1] = 0;
    bool trace_set = event_group_set(&stage12_evt_trace, STAGE12_TRACE_BIT) ==
                     STAGE12_TRACE_BIT;
    bits = 0;
    bool helpers_done = event_group_wait(&stage12_evt_done, STAGE12_TRACE_MASK,
                                         true, true, 8U, &bits) &&
                        bits == STAGE12_TRACE_MASK;
    bool priority_ok = trace_set && helpers_done && stage12_trace_count == 2U &&
                       stage12_trace_order[0] == 1U && stage12_trace_order[1] == 2U;
    event_group_clear(&stage12_evt_trace, ~0U);

    bool result = ok && any_ok && timeout_ok && all_ok && priority_ok;
    kprintf("[event] wait-any/clear/wait-all/timeout self-test %s (timeout=%llu ticks)\n",
            ok && any_ok && timeout_ok && all_ok ? "PASSED" : "FAILED",
            (unsigned long long)timeout_elapsed);
    kprintf("[event] priority wake order self-test %s (count=%u, order=%u,%u, bits=0x%x)\n",
            priority_ok ? "PASSED" : "FAILED",
            (unsigned)stage12_trace_count,
            (unsigned)stage12_trace_order[0],
            (unsigned)stage12_trace_order[1],
            (unsigned)bits);
    return result;
}

static bool stage12_mailbox_selftest(void)
{
    struct mailbox *mailbox = &stage12_mailbox;
    uint32_t out = 0;
    uint32_t first = 0x11112222U;
    uint32_t second = 0x33334444U;
    bool ok = !mailbox_recv(mailbox, &out, MAILBOX_NO_WAIT);

    bool sent = mailbox_send(mailbox, &first, MAILBOX_NO_WAIT);
    bool full_no_wait = !mailbox_send(mailbox, &second, MAILBOX_NO_WAIT);
    uint64_t t0 = timer_get_ticks();
    bool full_timeout = !mailbox_send(mailbox, &second, 2U);
    uint64_t full_elapsed = timer_get_ticks() - t0;
    bool got = mailbox_recv(mailbox, &out, MAILBOX_NO_WAIT) && out == first;

    t0 = timer_get_ticks();
    bool empty_timeout = !mailbox_recv(mailbox, &out, 2U);
    uint64_t empty_elapsed = timer_get_ticks() - t0;
    ok = ok && sent && full_no_wait && full_timeout && full_elapsed >= 2U &&
         got && empty_timeout && empty_elapsed >= 2U;

    struct stage12_mailbox_isr_ctx rx_ctx = {
        .mailbox = mailbox,
        .value = 0x5A5A1234U,
        .received = 0,
        .fired = 0,
        .observed = SOFT_TIMER_CTX_NONE,
        .irq_enabled = true,
        .ok = false,
    };
    int rx_timer = soft_timer_create("mb_rx", stage12_mailbox_send_isr_cb, &rx_ctx,
                                     SOFT_TIMER_CTX_SOFTIRQ);
    t0 = timer_get_ticks();
    bool rx_ok = rx_timer != SOFT_TIMER_ID_INVALID &&
                 soft_timer_start(rx_timer, 3U, 0U);
    out = 0;
    rx_ok = rx_ok && mailbox_recv(mailbox, &out, MAILBOX_WAIT_FOREVER) &&
            out == rx_ctx.value;
    uint64_t rx_elapsed = timer_get_ticks() - t0;
    rx_ok = rx_ok && rx_elapsed >= 3U && rx_ctx.fired == 1U && rx_ctx.ok &&
            rx_ctx.observed == SOFT_TIMER_CTX_SOFTIRQ && !rx_ctx.irq_enabled;
    if (rx_timer != SOFT_TIMER_ID_INVALID) {
        soft_timer_stop(rx_timer);
    }

    uint32_t old_value = 0xAAAA0001U;
    uint32_t new_value = 0xBBBB0002U;
    bool prefill = mailbox_send(mailbox, &old_value, MAILBOX_NO_WAIT);
    struct stage12_mailbox_isr_ctx tx_ctx = {
        .mailbox = mailbox,
        .value = 0,
        .received = 0,
        .fired = 0,
        .observed = SOFT_TIMER_CTX_NONE,
        .irq_enabled = true,
        .ok = false,
    };
    int tx_timer = soft_timer_create("mb_tx", stage12_mailbox_recv_isr_cb, &tx_ctx,
                                     SOFT_TIMER_CTX_SOFTIRQ);
    t0 = timer_get_ticks();
    bool tx_ok = prefill && tx_timer != SOFT_TIMER_ID_INVALID &&
                 soft_timer_start(tx_timer, 3U, 0U);
    bool blocking_sent = tx_ok && mailbox_send(mailbox, &new_value, MAILBOX_WAIT_FOREVER);
    uint64_t tx_elapsed = timer_get_ticks() - t0;
    tx_ok = tx_ok && blocking_sent && tx_elapsed >= 3U && tx_ctx.fired == 1U &&
            tx_ctx.ok && tx_ctx.received == old_value &&
            tx_ctx.observed == SOFT_TIMER_CTX_SOFTIRQ && !tx_ctx.irq_enabled;
    out = 0;
    bool got_new = tx_ok && mailbox_recv(mailbox, &out, MAILBOX_NO_WAIT) &&
                   out == new_value;
    if (tx_timer != SOFT_TIMER_ID_INVALID) {
        soft_timer_stop(tx_timer);
    }
    ok = ok && rx_ok && tx_ok && got_new;

    kprintf("[mailbox] fixed blocking/timeout/ISR-wake self-test %s (full_timeout=%llu, empty_timeout=%llu, rx_block=%llu, tx_block=%llu ticks)\n",
            ok ? "PASSED" : "FAILED",
            (unsigned long long)full_elapsed,
            (unsigned long long)empty_elapsed,
            (unsigned long long)rx_elapsed,
            (unsigned long long)tx_elapsed);

    uintptr_t ptr_storage[1] = { 0 };
    struct mailbox ptr_mailbox;
    uint32_t target = 0xABCDU;
    uint32_t fallback = 0x1234U;
    void *got_ptr = NULL;
    bool ptr_ok = mailbox_init_ptr(&ptr_mailbox, ptr_storage);
    ptr_ok = ptr_ok && mailbox_send_ptr(&ptr_mailbox, &target, MAILBOX_NO_WAIT);
    ptr_ok = ptr_ok && !mailbox_send_ptr(&ptr_mailbox, &fallback, MAILBOX_NO_WAIT);
    ptr_ok = ptr_ok && mailbox_recv_ptr(&ptr_mailbox, &got_ptr, MAILBOX_NO_WAIT) &&
             got_ptr == &target;
    ptr_ok = ptr_ok && mailbox_send_ptr_from_isr(&ptr_mailbox, NULL);
    ptr_ok = ptr_ok && mailbox_recv_ptr_from_isr(&ptr_mailbox, &got_ptr) &&
             got_ptr == NULL;
    kprintf("[mailbox] pointer helpers self-test %s (send/recv/ISR)\n",
            ptr_ok ? "PASSED" : "FAILED");
    return ok && ptr_ok;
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

    bool timer_ok = stage12_timer_selftest();
    bool event_ok = stage12_event_selftest();
    bool mailbox_ok = stage12_mailbox_selftest();
    kprintf("[stage12] soft timer/event flags/mailbox self-test %s\n",
            timer_ok && event_ok && mailbox_ok ? "PASSED" : "FAILED");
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
        kprintf("[shell] commands: help, ps, diag, timers, ticks\n");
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

    if (text_eq(cmd, "timers")) {
        soft_timer_diag_print();
        event_group_diag_print("evt_trace", &stage12_evt_trace);
        event_group_diag_print("evt_done", &stage12_evt_done);
        event_group_diag_print("evt_park", &stage12_evt_park);
        mailbox_diag_print("mb_demo", &stage12_mailbox);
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
    kprintf("[shell] Stage 12 shell ready (help, ps, diag, timers, ticks)\n");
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
    kprintf("[mini-os] Stage 12: software timers, event flags, and mailboxes.\n");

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

    bool stage12_ready = stage12_runtime_init();
    int timer_id = soft_timer_init(PRIORITY_TIMER_SERVICE);
    int test_id = thread_create_with_priority("selftest", thread_msgq_test, PRIORITY_SELFTEST);
    int shell_id = thread_create_with_priority("shell", thread_shell, PRIORITY_SHELL);
    int evt_high_id = thread_create_with_priority("evt_high", thread_evt_high, PRIORITY_EVT_HIGH);
    int evt_low_id = thread_create_with_priority("evt_low", thread_evt_low, PRIORITY_EVT_LOW);
    int worker_id = thread_create_with_priority("worker", thread_worker, PRIORITY_WORKER);
    if (!stage12_ready || timer_id < 0 || !uart_q_ok || !msgq_ok ||
        test_id < 0 || shell_id < 0 || evt_high_id < 0 || evt_low_id < 0 ||
        worker_id < 0) {
        kprintf("[thread] ERROR: Stage 12 initialization failed\n");
        for (;;) {
            arch_wfi();
        }
    }

    kprintf("[thread] scheduler ready: timer id=%d p=%u, selftest id=%d p=%u, shell id=%d p=%u\n",
            timer_id, (unsigned)PRIORITY_TIMER_SERVICE,
            test_id, (unsigned)PRIORITY_SELFTEST,
            shell_id, (unsigned)PRIORITY_SHELL);
    kprintf("[thread] event helpers: evt_high id=%d p=%u, evt_low id=%d p=%u; worker id=%d p=%u; idle built-in\n",
            evt_high_id, (unsigned)PRIORITY_EVT_HIGH,
            evt_low_id, (unsigned)PRIORITY_EVT_LOW,
            worker_id, (unsigned)PRIORITY_WORKER);
    kprintf("[timer] pool=%u, job_ring=16, contexts=softirq(IRQ-off)/thread(service)\n",
            (unsigned)MAX_SOFT_TIMERS);
    kprintf("[thread] stack guard: %u canary words, usable=%lu B; checks on tick/yield/reschedule\n",
            (unsigned)THREAD_STACK_GUARD_WORDS,
            (unsigned long)THREAD_STACK_USABLE_BYTES);

    uart_set_rx_callback(uart_rx_callback);
    uart_enable_rx_irq();
    kprintf("[uart] PL011 RX IRQ %u enabled; RX queue capacity %u\n",
            (unsigned)IRQ_UART0, (unsigned)UART_RX_QUEUE_CAPACITY);
    kprintf("[thread] starting Stage 12 shell (Ctrl-A X to quit)\n");

    arch_irq_enable();
    thread_start();
}
