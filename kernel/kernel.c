#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "arch/atomic.h"
#include "arch/cpu.h"
#include "arch/irq.h"
#include "arch/mmu.h"
#include "arch/spinlock.h"
#include "arch/trap.h"
#include "bsp/board.h"
#include "bsp/timer.h"
#include "bsp/uart.h"
#include "kernel/event.h"
#include "kernel/kprintf.h"
#include "kernel/mailbox.h"
#include "kernel/msgq.h"
#include "kernel/pmm.h"
#include "kernel/smp.h"
#include "kernel/sync.h"
#include "kernel/thread.h"
#include "kernel/timer.h"

/*
 * mini-os 当前能力与性能概览（第 0~13 阶段）
 * mini-os current capabilities and performance overview (Stages 0-13)
 *
 * 运行环境与边界 / Runtime environment and boundaries
 * - AArch64 EL1h 裸机、QEMU virt；C + 少量汇编，-ffreestanding，无 libc。
 *   AArch64 EL1h bare metal on QEMU virt; C + small asm, -ffreestanding, no libc.
 * - 无用户态/系统调用；QEMU 默认 4 核启动，启动 CPU 运行调度器，从核接收 SGI
 *   后执行共享 work 函数并回到 WFE 空闲循环（不做任务迁移）；32 级静态优先级；
 *   MMU 默认关闭，可通过 MINI_OS_MMU_EXPERIMENT 启用恒等映射实验。
 *   No user mode/syscalls; QEMU boots 4 CPUs by default, the boot CPU owns the scheduler,
 *   and secondaries handle SGI work callbacks then return to a WFE idle loop (no task
 *   migration); 32 static scheduler priorities; MMU is off by default with an opt-in
 *   identity-map experiment via MINI_OS_MMU_EXPERIMENT.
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
 *   help/ps/diag/timers/ticks/smp。
 *   UART: PL011 UART0 115200 8N1; kprintf polls TX; RX IRQ via SPI1/INTID33 drains
 *   FIFO into a 64-byte message queue; interactive shell handles
 *   help/ps/diag/timers/ticks/smp.
 * - 中断：GICv2 + Generic Timer PPI30（100 Hz）+ UART0 SPI1 + SGI 0~15；
 *   IRQ 入口保存 x0-x30/ELR/SPSR；arch_irq_save()/arch_irq_restore() 维护每核
 *   嵌套层数，阻塞接口拒绝关中断调用；IRQ 唤醒更高优先级线程时，EOI 后立即
 *   thread_irq_preempt()；SGI 进入 smp_ipi_handler() 处理 ping/pong 与 work 唤醒。
 *   IRQ: GICv2 + Generic Timer PPI30 (100 Hz) + UART0 SPI1 + SGI 0-15; IRQ entry
 *   saves x0-x30/ELR/SPSR; UART0 SPI33 is explicitly targeted to boot CPU0 via
 *   GICD_ITARGETSR[33]; nested guards are per-CPU and blocking APIs reject IRQ-off
 *   calls; if an IRQ wakes a higher-priority thread, thread_irq_preempt() switches
 *   after EOI; SGIs dispatch to smp_ipi_handler() for ping/pong and work wakeups.
 * - 内存：起始/大小/顶部预留由 BSP 的 BOARD_RAM_* 宏提供；4 KiB 页、位图 PMM；
 *   alloc/free 带范围、对齐、内核保留区和重复释放检查，启动时做 4 页自检；
 *   pmm_lock 保护位图、search_hint 与计数，多核并发分配不重叠。
 *   Memory: board RAM bounds come from BOARD_RAM_*; 4 KiB pages and bitmap PMM;
 *   alloc/free check range, alignment, reserved kernel area, and double-free; 4-page
 *   self-test; pmm_lock protects bitmap, search_hint, and counters across CPUs.
 * - 线程：7 个 TCB = 1 个内建 idle + 最多 6 个用户线程，每个 16 KiB 独立内核栈；
 *   selftest/shell/worker/timer service/evt_high/evt_low 分工演示消息队列、IPC、UART
 *   回调与后台心跳；READY/RUNNING/BLOCKED/FAULTED 状态机，32 级优先级抢占 + 同优先级
 *   RR，并保留 thread_yield()；os_delay()/os_sleep() 按 tick 阻塞，高优先级线程到期后
 *   可立即抢占；新线程经 trampoline 启动，退出后自动切到下一个最高优先级 READY 线程；
 *   无就绪线程时 idle 执行 arch_wfi()，不忙等；每个栈底部保留 2 字 canary 与填充模式，
 *   tick/yield/reschedule 校验 canary 与 SP 范围，失败标记 FAULTED 并隔离且不再入队；
 *   thread_snapshot() 获取 sched_lock 并关本地 IRQ 复制元数据、run/tick 计数与
 *   栈水位/canary 状态供 ps/diag 使用；current/need_resched/bootstrap_sp 已迁移到
 *   每核 cpu_local；selftest 故意破坏 canary 验证告警与隔离，shell 继续运行。
 *   Threads: 7 TCBs = 1 built-in idle + up to 6 user threads, each with a 16 KiB stack;
 *   selftest/shell/worker/timer service/evt_high/evt_low demonstrate msgq, IPC, UART
 *   callback, and heartbeat; READY/RUNNING/BLOCKED/FAULTED state machine with 32-level
 *   priority preemption, same-priority RR, and thread_yield(); tick-based blocking
 *   delay/sleep allows immediate preemption on expiry; trampoline starts new threads and
 *   exit switches to the highest READY thread; idle runs arch_wfi() when nothing else is
 *   ready; each stack reserves a 2-word canary and fill pattern; tick/yield/reschedule
 *   checks canary and SP bounds, marks failures FAULTED and isolates them from re-enqueue;
 *   thread_snapshot() takes sched_lock with local IRQs masked and copies metadata, run/tick
 *   counters, stack watermark, and canary state for ps/diag; current/need_resched/
 *   bootstrap_sp live in per-CPU cpu_local; the selftest deliberately corrupts its canary
 *   to verify the warning and isolation while the shell stays alive.
 * - MMU：默认关闭；-DMINI_OS_MMU_EXPERIMENT=ON 构建安装 4 KiB 对齐静态 L1 恒等表，
 *   映射两个 1 GiB block：低 1 GiB 为 Attr1 Device-nGnRnE（PXN/UXN），0x40000000
 *   起始窗口为 Attr0 Normal WBWA inner-shareable；配置 MAIR/TCR/TTBR0/TTBR1，
 *   打开 SCTLR_EL1.M/C/I 并清 WXN；关闭时 arch_mmu_init() 为空操作。
 *   MMU: off by default; -DMINI_OS_MMU_EXPERIMENT=ON installs a 4 KiB-aligned static L1
 *   identity table mapping two 1 GiB blocks: low 1 GiB is Attr1 Device-nGnRnE (PXN/UXN)
 *   and the 0x40000000 window is Attr0 Normal WBWA inner-shareable; programs
 *   MAIR/TCR/TTBR0/TTBR1, enables SCTLR_EL1.M/C/I, clears WXN; arch_mmu_init() is a no-op
 *   when disabled; secondaries call arch_mmu_init_secondary() to enable the same map.
 * - SMP：ARCH_MAX_CPUS=8，QEMU DTB 声明 PSCI method=hvc，CPU_ON 启动 context_id=1..7
 *   的从核；从核初始化 TPIDR_EL1 CPU-local、VBAR、MMU、banked GICv2 SGI 后置位
 *   online mask 并进入 WFE 循环；asm spinlock 使用 LDXR/STXR acquire/release 与
 *   WFE/SEV，smp_parallel_run() 通过 SGI 2 派发 work 并等待 done mask，SGI 0/1 验证
 *   ping/pong；smp 自测并发验证互斥、PMM、快照与第 8 个软件定时器槽，`smp` 命令打印状态。
 *   SMP: ARCH_MAX_CPUS=8; QEMU DTB declares PSCI method=hvc and CPU_ON starts secondaries
 *   for context_id=1..7; each secondary initializes its TPIDR_EL1 CPU-local block, VBAR,
 *   MMU, and banked GICv2 SGIs, sets its online bit, and enters a WFE loop; asm spinlocks
 *   use LDXR/STXR acquire/release with WFE/SEV; smp_parallel_run() dispatches work via
 *   SGI 2 and waits on a done mask; SGI 0/1 verify ping/pong; SMP self-tests concurrently
 *   validate mutual exclusion, PMM, snapshots, and the 8th soft-timer slot; `smp` prints state.
 * - 同步与 IPC 并发边界：sync/msgq/event/mailbox 仍以本地 IRQ 屏蔽保护状态，Stage 13
 *   从核只运行不调用阻塞 IPC 的共享 work 函数；从核不运行调度器，不迁移线程。
 *   Sync/IPC concurrency boundary: sync/msgq/event/mailbox still rely on local IRQ masking;
 *   Stage 13 secondaries only run shared work functions that do not block on IPC; the
 *   scheduler and thread migration remain boot-CPU only.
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
 * - kprintf 通过 console_lock（关本地 IRQ 获取）串行化轮询发送，避免多核/IRQ
 *   插入导致输出行交错；115200 下单行阻塞时间仍约 ~5 ms。
 *   kprintf serializes polled TX with console_lock (acquired with local IRQs masked)
 *   so multi-core/IRQ output lines do not interleave; a line still blocks ~5 ms at 115200.
 *
 * 资源与复杂度 / Resources and complexity
 * - Stage 13 默认构建内核镜像结束约 0x4005ada0（~362 KiB）；PMM 可用 32512 页，
 *   启动后空闲 32421 页（约 126.6 MiB）；静态线程栈 7 x 16 KiB = 112 KiB，从核
 *   启动栈 8 x 16 KiB = 128 KiB，UART RX 队列静态缓冲 64 B。启用 MMU 实验后观测为
 *   镜像结束约 0x4005d0a0（~372 KiB）、空闲 32418 页；数值随构建选项变化。
 *   Stage 13 default image ends near 0x4005ada0 (~362 KiB); PMM has 32512 usable pages
 *   and 32421 free after boot (~126.6 MiB); static thread stacks use 7 x 16 KiB = 112 KiB,
 *   secondary boot stacks use 8 x 16 KiB = 128 KiB, and the UART RX buffer uses 64 B.
 *   With the MMU experiment, image ends near 0x4005d0a0 (~372 KiB) with 32418 free pages;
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

#define STAGE13_BARRIER_TIMEOUT_MS 500U
#define STAGE13_LOCK_ITERS 48U
#define STAGE13_PMM_ITERS 8U
#define STAGE13_SNAPSHOT_ITERS 12U
#define STAGE13_TIMER_ITERS 16U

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

static uint64_t stage13_counter_now(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value) :: "memory");
    return value;
}

static uint64_t stage13_counter_hz(void)
{
    uint64_t value;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value) :: "memory");
    return value != 0 ? value : 62500000ULL;
}

static uint64_t stage13_deadline_ms(uint32_t ms)
{
    return stage13_counter_now() +
           stage13_counter_hz() * (uint64_t)ms / 1000ULL;
}

static void stage13_relax(void)
{
    __asm__ volatile("yield" ::: "memory");
}

static void stage13_mark_error(volatile uint32_t *errors)
{
    (void)arch_atomic_fetch_add_u32(errors, 1U);
}

static bool stage13_barrier_wait(volatile uint32_t *arrived, uint32_t participants)
{
    if (participants <= 1U) {
        return true;
    }

    (void)arch_atomic_fetch_add_u32(arrived, 1U);
    uint64_t deadline = stage13_deadline_ms(STAGE13_BARRIER_TIMEOUT_MS);
    while (arch_atomic_load_acquire_u32(arrived) < participants) {
        if (stage13_counter_now() >= deadline) {
            return false;
        }
        stage13_relax();
    }
    return true;
}

struct stage13_lock_ctx {
    struct spinlock lock;
    uint32_t participants;
    uint32_t iterations;
    volatile uint32_t arrived;
    volatile uint32_t inside;
    volatile uint32_t shared_counter;
    volatile uint32_t errors;
};

static void stage13_lock_worker(void *arg)
{
    struct stage13_lock_ctx *ctx = (struct stage13_lock_ctx *)arg;

    if (!stage13_barrier_wait(&ctx->arrived, ctx->participants)) {
        stage13_mark_error(&ctx->errors);
        return;
    }

    for (uint32_t i = 0; i < ctx->iterations; i++) {
        irq_state_t state = spin_lock_irqsave(&ctx->lock);

        if (arch_irq_enabled() || arch_irq_nest() == 0U) {
            stage13_mark_error(&ctx->errors);
        }
        if (ctx->inside != 0U) {
            stage13_mark_error(&ctx->errors);
        }
        ctx->inside = 1U;
        for (volatile uint32_t spin = 0; spin < 64U; spin++) {
        }
        ctx->shared_counter++;
        ctx->inside = 0U;

        spin_unlock_irqrestore(&ctx->lock, state);
    }
}

struct stage13_pmm_ctx {
    uint32_t participants;
    volatile uint32_t start_arrived;
    volatile uint32_t held_arrived;
    volatile uint32_t errors;
    void *pages[ARCH_MAX_CPUS];
};

static void stage13_pmm_worker(void *arg)
{
    struct stage13_pmm_ctx *ctx = (struct stage13_pmm_ctx *)arg;
    uint32_t id = arch_cpu_id();

    if (id >= ARCH_MAX_CPUS) {
        stage13_mark_error(&ctx->errors);
        return;
    }
    if (!stage13_barrier_wait(&ctx->start_arrived, ctx->participants)) {
        stage13_mark_error(&ctx->errors);
        return;
    }

    void *page = alloc_page();
    ctx->pages[id] = page;
    if (page == NULL) {
        stage13_mark_error(&ctx->errors);
    } else {
        if (((uintptr_t)page & (PAGE_SIZE - 1UL)) != 0 ||
            (uintptr_t)page < pmm_kernel_end()) {
            stage13_mark_error(&ctx->errors);
        }
        volatile uint8_t *p = (volatile uint8_t *)page;
        uint8_t seed = (uint8_t)(0x40U + (uint8_t)(id * 17U));
        for (size_t i = 0; i < PAGE_SIZE; i++) {
            p[i] = (uint8_t)(seed + (uint8_t)(i * 7U));
        }
    }

    if (!stage13_barrier_wait(&ctx->held_arrived, ctx->participants)) {
        stage13_mark_error(&ctx->errors);
    }

    if (page != NULL) {
        volatile uint8_t *p = (volatile uint8_t *)page;
        uint8_t seed = (uint8_t)(0x40U + (uint8_t)(id * 17U));
        for (size_t i = 0; i < PAGE_SIZE; i++) {
            if (p[i] != (uint8_t)(seed + (uint8_t)(i * 7U))) {
                stage13_mark_error(&ctx->errors);
                break;
            }
        }
        for (uint32_t other = 0; other < ARCH_MAX_CPUS; other++) {
            if (other != id && ctx->pages[other] != NULL &&
                pages_overlap(page, ctx->pages[other])) {
                stage13_mark_error(&ctx->errors);
            }
        }
        free_page(page);
    }

    for (uint32_t i = 0; i < STAGE13_PMM_ITERS; i++) {
        void *p = alloc_page();
        if (p == NULL) {
            stage13_mark_error(&ctx->errors);
            continue;
        }
        if (((uintptr_t)p & (PAGE_SIZE - 1UL)) != 0 ||
            (uintptr_t)p < pmm_kernel_end()) {
            stage13_mark_error(&ctx->errors);
            continue;
        }
        free_page(p);
    }
}

struct stage13_snapshot_ctx {
    uint32_t participants;
    uint32_t iterations;
    uint32_t expected_mask;
    volatile uint32_t arrived;
    volatile uint32_t errors;
    volatile uint32_t seen_mask;
    volatile uint32_t cpu_ids[ARCH_MAX_CPUS];
    volatile uint32_t mmu_on[ARCH_MAX_CPUS];
    volatile uint32_t snapshots;
};

static void stage13_snapshot_worker(void *arg)
{
    struct stage13_snapshot_ctx *ctx = (struct stage13_snapshot_ctx *)arg;
    uint32_t id = arch_cpu_id();
    bool valid = id < ARCH_MAX_CPUS;

    if (!valid) {
        stage13_mark_error(&ctx->errors);
    }
    if (!stage13_barrier_wait(&ctx->arrived, ctx->participants)) {
        stage13_mark_error(&ctx->errors);
        return;
    }
    if (valid) {
        ctx->cpu_ids[id] = id;
        ctx->mmu_on[id] = arch_mmu_enabled() ? 1U : 0U;
        (void)arch_atomic_fetch_or_u32(&ctx->seen_mask, 1U << id);
    }

    for (uint32_t i = 0; i < ctx->iterations; i++) {
        struct thread_info infos[MAX_THREADS];
        int count = thread_snapshot(infos, MAX_THREADS);
        if (count <= 0 || count > MAX_THREADS) {
            stage13_mark_error(&ctx->errors);
        } else {
            (void)arch_atomic_fetch_add_u32(&ctx->snapshots, 1U);
        }
    }
}

struct stage13_timer_ctx {
    int timer_id;
    uint32_t participants;
    uint32_t iterations;
    struct event_group fired;
    volatile uint32_t arrived;
    volatile uint32_t errors;
    volatile uint32_t callbacks;
};

static void stage13_timer_cb(void *arg)
{
    struct stage13_timer_ctx *ctx = (struct stage13_timer_ctx *)arg;

    (void)arch_atomic_fetch_add_u32(&ctx->callbacks, 1U);
    event_group_set_from_isr(&ctx->fired, 1U);
}

static void stage13_timer_worker(void *arg)
{
    struct stage13_timer_ctx *ctx = (struct stage13_timer_ctx *)arg;

    if (!stage13_barrier_wait(&ctx->arrived, ctx->participants)) {
        stage13_mark_error(&ctx->errors);
        return;
    }

    for (uint32_t i = 0; i < ctx->iterations; i++) {
        if (!soft_timer_start(ctx->timer_id, 1000U, 0U)) {
            stage13_mark_error(&ctx->errors);
            break;
        }
        if (!soft_timer_stop(ctx->timer_id)) {
            stage13_mark_error(&ctx->errors);
            break;
        }
    }
}

static bool stage13_selftest(void)
{
    uint32_t online = smp_online_count();
    uint32_t mask = smp_online_mask();
    bool ok = true;

    uint32_t sent = 0;
    uint32_t pongs = 0;
    bool ipi_ok = smp_ipi_ping_all(&sent, &pongs) &&
                  online > 0U && sent == online - 1U && pongs == sent;
    kprintf("[smp] IPI ping/pong self-test %s (online=%u sent=%u pong=%u)\n",
            ipi_ok ? "PASSED" : "FAILED",
            (unsigned)online, (unsigned)sent, (unsigned)pongs);
    ok = ok && ipi_ok;

    struct stage13_lock_ctx lock_ctx;
    spin_lock_init(&lock_ctx.lock);
    lock_ctx.participants = online;
    lock_ctx.iterations = STAGE13_LOCK_ITERS;
    lock_ctx.arrived = 0U;
    lock_ctx.inside = 0U;
    lock_ctx.shared_counter = 0U;
    lock_ctx.errors = 0U;
    uint32_t lock_participants = smp_parallel_run(stage13_lock_worker, &lock_ctx);
    uint32_t lock_errors = arch_atomic_load_acquire_u32(&lock_ctx.errors);
    uint32_t lock_expected = online * STAGE13_LOCK_ITERS;
    bool lock_ok = lock_participants == online && lock_errors == 0U &&
                   lock_ctx.shared_counter == lock_expected;
    kprintf("[smp] spinlock IRQ-safe mutual-exclusion self-test %s (participants=%u/%u errors=%u counter=%u/%u)\n",
            lock_ok ? "PASSED" : "FAILED",
            (unsigned)lock_participants, (unsigned)online, (unsigned)lock_errors,
            (unsigned)lock_ctx.shared_counter, (unsigned)lock_expected);
    ok = ok && lock_ok;

    struct stage13_pmm_ctx pmm_ctx;
    pmm_ctx.participants = online;
    pmm_ctx.start_arrived = 0U;
    pmm_ctx.held_arrived = 0U;
    pmm_ctx.errors = 0U;
    for (uint32_t i = 0; i < ARCH_MAX_CPUS; i++) {
        pmm_ctx.pages[i] = NULL;
    }
    uint64_t free_before = pmm_free_pages();
    uint32_t pmm_participants = smp_parallel_run(stage13_pmm_worker, &pmm_ctx);
    uint64_t free_after = pmm_free_pages();
    uint32_t pmm_errors = arch_atomic_load_acquire_u32(&pmm_ctx.errors);
    bool pmm_ok = pmm_participants == online && pmm_errors == 0U &&
                  free_before == free_after;
    kprintf("[smp] concurrent PMM alloc/free self-test %s (participants=%u/%u errors=%u free=%llu/%llu)\n",
            pmm_ok ? "PASSED" : "FAILED",
            (unsigned)pmm_participants, (unsigned)online, (unsigned)pmm_errors,
            (unsigned long long)free_before, (unsigned long long)free_after);
    ok = ok && pmm_ok;

    struct stage13_snapshot_ctx snap_ctx;
    snap_ctx.participants = online;
    snap_ctx.iterations = STAGE13_SNAPSHOT_ITERS;
    snap_ctx.expected_mask = mask;
    snap_ctx.arrived = 0U;
    snap_ctx.errors = 0U;
    snap_ctx.seen_mask = 0U;
    snap_ctx.snapshots = 0U;
    for (uint32_t i = 0; i < ARCH_MAX_CPUS; i++) {
        snap_ctx.cpu_ids[i] = 0U;
        snap_ctx.mmu_on[i] = 0U;
    }
    uint32_t snap_participants = smp_parallel_run(stage13_snapshot_worker, &snap_ctx);
    uint32_t snap_errors = arch_atomic_load_acquire_u32(&snap_ctx.errors);
    uint32_t snap_seen = arch_atomic_load_acquire_u32(&snap_ctx.seen_mask);
    uint32_t snap_count = arch_atomic_load_acquire_u32(&snap_ctx.snapshots);
    uint32_t boot_mmu = arch_mmu_enabled() ? 1U : 0U;
    bool snap_ok = snap_participants == online && snap_errors == 0U &&
                   snap_seen == mask && snap_count == online * STAGE13_SNAPSHOT_ITERS;
    for (uint32_t id = 0; id < ARCH_MAX_CPUS; id++) {
        if ((mask & (1U << id)) == 0U) {
            continue;
        }
        if (snap_ctx.cpu_ids[id] != id || snap_ctx.mmu_on[id] != boot_mmu) {
            snap_ok = false;
        }
    }
    kprintf("[smp] per-CPU snapshot/MMU identity self-test %s (participants=%u/%u seen=0x%x mask=0x%x snapshots=%u errors=%u mmu=%u)\n",
            snap_ok ? "PASSED" : "FAILED",
            (unsigned)snap_participants, (unsigned)online,
            (unsigned)snap_seen, (unsigned)mask, (unsigned)snap_count,
            (unsigned)snap_errors, (unsigned)boot_mmu);
    ok = ok && snap_ok;

    struct stage13_timer_ctx timer_ctx;
    timer_ctx.timer_id = -1;
    timer_ctx.participants = online;
    timer_ctx.iterations = STAGE13_TIMER_ITERS;
    timer_ctx.arrived = 0U;
    timer_ctx.errors = 0U;
    timer_ctx.callbacks = 0U;
    event_group_init(&timer_ctx.fired);
    int smp_timer_id = soft_timer_create("smp_timer", stage13_timer_cb, &timer_ctx,
                                         SOFT_TIMER_CTX_SOFTIRQ);
    bool timer_ok = smp_timer_id != SOFT_TIMER_ID_INVALID;
    uint32_t timer_participants = 0;
    uint32_t timer_errors = 0;
    uint32_t early_callbacks = 0;
    uint32_t timer_bits = 0;
    uint64_t timer_elapsed = 0;
    uint32_t timer_callbacks = 0;

    if (timer_ok) {
        timer_ctx.timer_id = smp_timer_id;
        timer_participants = smp_parallel_run(stage13_timer_worker, &timer_ctx);
        timer_errors = arch_atomic_load_acquire_u32(&timer_ctx.errors);
        early_callbacks = arch_atomic_load_acquire_u32(&timer_ctx.callbacks);
        (void)soft_timer_stop(smp_timer_id);

        arch_atomic_store_release_u32(&timer_ctx.callbacks, 0U);
        event_group_init(&timer_ctx.fired);
        uint64_t timer_start = timer_get_ticks();
        bool armed = soft_timer_start(smp_timer_id, 3U, 0U);
        bool fired = event_group_wait(&timer_ctx.fired, 1U, true, true, 20U, &timer_bits) &&
                     timer_bits == 1U;
        timer_elapsed = timer_get_ticks() - timer_start;
        (void)soft_timer_stop(smp_timer_id);
        timer_callbacks = arch_atomic_load_acquire_u32(&timer_ctx.callbacks);
        timer_ok = timer_participants == online && timer_errors == 0U &&
                   early_callbacks == 0U && armed && fired &&
                   timer_elapsed >= 3U && timer_callbacks == 1U;
    }
    kprintf("[smp] timer start/stop lock and final fire self-test %s (participants=%u/%u errors=%u early=%u fired=%u elapsed=%llu callbacks=%u)\n",
            timer_ok ? "PASSED" : "FAILED",
            (unsigned)timer_participants, (unsigned)online, (unsigned)timer_errors,
            (unsigned)early_callbacks, (unsigned)timer_bits,
            (unsigned long long)timer_elapsed, (unsigned)timer_callbacks);
    return ok && timer_ok;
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
    bool stage13_ok = stage13_selftest();
    kprintf("[stage13] SMP bring-up/IPI/locking self-test %s\n",
            stage13_ok ? "PASSED" : "FAILED");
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
        kprintf("[shell] commands: help, ps, diag, timers, ticks, smp\n");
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

    if (text_eq(cmd, "smp")) {
        smp_diag_print();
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
    kprintf("[shell] Stage 13 shell ready (help, ps, diag, timers, ticks, smp)\n");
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
    arch_cpu_local_init(0);
    arch_trap_init();
    board_init();
    pmm_init();
    arch_mmu_init();
    thread_init();
    uint32_t smp_cpus = smp_init();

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
    kprintf("[mini-os] Stage 13: per-CPU state, spinlocks, PSCI CPU_ON, and SGIs (%u CPU online).\n",
            (unsigned)smp_cpus);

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
    if (!stage12_ready || smp_cpus == 0U || timer_id < 0 || !uart_q_ok || !msgq_ok ||
        test_id < 0 || shell_id < 0 || evt_high_id < 0 || evt_low_id < 0 ||
        worker_id < 0) {
        kprintf("[thread] ERROR: Stage 13 initialization failed\n");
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
    kprintf("[thread] starting Stage 13 shell (Ctrl-A X to quit)\n");

    arch_irq_enable();
    thread_start();
}
