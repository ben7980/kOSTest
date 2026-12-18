# mini-os (AArch64)

一个面向 ARM AArch64 的极简裸机操作系统工程。当前已完成第 0~13 阶段：交叉编译与 QEMU `virt` 启动、PL011 UART 与 `kprintf`、GICv2/Generic Timer 中断、异常向量、位图 PMM、独立内核栈线程、抢占式优先级调度与阻塞延时、分层构建、信号量/互斥锁与优先级继承、UART RX 消息队列和交互 shell、栈 canary 诊断与可选 MMU 恒等映射、软件定时器/事件标志组/邮箱，以及多核 SMP 启动、IPI、每核状态和 IRQ-safe spinlock。

第 13 阶段通过 PSCI `CPU_ON` 启动 QEMU 从核（最多 8 个逻辑 CPU，默认 QEMU `-smp 4`）；从核初始化每核 CPU-local、异常向量、可选 MMU 与 GICv2 banked SGI 后进入 WFE 空闲循环，由 SGI 派发共享 work 并完成 IPI ping/pong。启动 CPU 仍独占线程调度器，当前不支持线程迁移；`pmm_lock`、`timer_lock`、`sched_lock`、`console_lock` 保护多核共享路径。

## 1. 目标平台与约定

| 项目 | 说明 |
| --- | --- |
| 架构 | ARM AArch64 (`aarch64`) |
| 语言 | C + 少量 GNU 汇编 |
| 宿主机 | Ubuntu 22.04 x86_64（已在真实环境验证） |
| 交叉编译器 | `aarch64-linux-gnu-gcc` 11.4.0 |
| 模拟器 | `qemu-system-aarch64` 6.2.0（`-machine virt,gic-version=2 -cpu cortex-a72`） |
| SMP | 默认 `-smp 4`；`BOARD_QEMU_SMP` 可覆盖；`ARCH_MAX_CPUS=8`，PSCI `CPU_ON` 经 HVC 调用 |
| MMU | 默认关闭；`-DMINI_OS_MMU_EXPERIMENT=ON` 启用 4 KiB 对齐静态 L1 恒等映射 |
| 构建系统 | CMake 3.22.1 + Ninja 1.10.1 |
| 调试器 | `gdb-multiarch` 12.1 |
| 内核加载地址 | `0x40000000`（QEMU `virt` 内存起始地址） |
| 物理内存 | `0x40000000 - 0x48000000`（128 MiB，顶部 1 MiB 预留） |
| 页大小 | 4 KiB，位图（bitmap）物理页分配器 |
| 串口 | PL011 UART0，物理地址 `0x09000000` |
| 中断控制器 | GICv2：GICD `0x08000000`，GICC `0x08010000` |
| 定时器 | ARM Generic Timer 物理定时器（CNTP），PPI 中断号 30，100Hz |

## 2. 编译环境搭建

在 Ubuntu 22.04 上执行：

```bash
sudo apt-get update
sudo apt-get install -y \
    gcc-aarch64-linux-gnu \
    binutils-aarch64-linux-gnu \
    qemu-system-arm \
    gdb-multiarch \
    cmake \
    ninja-build
```

说明：

- `gcc-aarch64-linux-gnu`：AArch64 交叉编译器；`binutils-aarch64-linux-gnu` 提供 `aarch64-linux-gnu-objcopy`、`readelf`、`objdump`、`size` 等工具。
- `qemu-system-arm`：提供 `qemu-system-aarch64` 可执行文件。
- `gdb-multiarch`：系统自带的 `gdb` 通常只支持 x86_64，无法调试 AArch64 目标，必须使用 `gdb-multiarch`。
- 本工程使用 `-nostdlib -ffreestanding` 裸机编译，不依赖目标平台 libc。

### 验证工具链

```bash
aarch64-linux-gnu-gcc --version
aarch64-linux-gnu-objcopy --version
qemu-system-aarch64 --version
gdb-multiarch --version
cmake --version
ninja --version
```

所有命令均应正常输出版本信息。

## 3. 工程结构

```
.
├── CMakeLists.txt                  # ARCH/BOARD 选择、构建、QEMU SMP 运行、调试目标
├── cmake/aarch64-toolchain.cmake   # AArch64 交叉编译工具链配置
├── arch/aarch64/
│   ├── arch.cmake                  # 架构源文件、编译选项、QEMU/GDB 程序
│   ├── boot.S                      # 启动汇编：屏蔽异常、设置 SP_EL1、清零 bss、跳转 kmain
│   ├── smp_entry.S                 # 从核入口：设置从核栈并跳转 secondary_main
│   ├── vectors.S                   # 2 KiB 对齐异常向量表、现场保存/恢复、IRQ 入口
│   ├── context.S                   # 汇编级上下文切换：保存/恢复 x19~x30 与 SP
│   ├── cpu.c                       # TPIDR_EL1 CPU-local、每核状态定位
│   ├── psci.c                      # PSCI CPU_ON（QEMU HVC 通道）与探测
│   ├── irq.c                       # 每核 IRQ 嵌套计数与保存/恢复
│   ├── mmu.c                       # 可选 L1 恒等映射及从核 MMU 使能
│   ├── trap.c                      # VBAR_EL1 初始化、异常寄存器接口
│   └── include/arch/
│       ├── atomic.h                # LDAR/STLR、LDXR/STXR 原子原语
│       ├── barrier.h               # DSB/ISB/DMB 内存屏障封装
│       ├── cpu.h                   # WFI/WFE/SEV 等 CPU 操作
│       ├── irq.h                   # 开关中断与 DAIF 保存/恢复
│       ├── spinlock.h              # IRQ-safe 自旋锁及 IRQ 变体
│       ├── psci.h                  # PSCI CPU_ON 接口
│       ├── secondary_defs.h        # 从核栈与入口定义
│       ├── context.h / trap.h      # 上下文与 trap frame 声明
├── bsp/qemu_virt/
│   ├── board.cmake                 # 板级源文件、链接脚本、QEMU machine/cpu/memory/SMP
│   ├── board.c                     # 板级初始化：UART -> GIC -> Timer -> SMP
│   ├── uart.c                      # PL011 UART 初始化（115200 8N1）、轮询 TX、RX IRQ
│   ├── gic.c                       # GICv2 初始化、banked SGI、使能/应答/EOI
│   ├── timer.c                     # ARM Generic Timer（CNTP）100 Hz 周期中断
│   ├── linker.ld                   # QEMU virt 链接脚本（加载地址、段布局、64 KiB 栈）
│   └── include/bsp/                # board/uart/gic/timer 头文件
├── kernel/
│   ├── kernel.cmake                # 内核源文件与头文件目录
│   ├── kernel.c                    # kmain、各阶段自测、IPC/线程演示与 shell
│   ├── kprintf.c                   # console_lock 保护的 kprintf / ksnprintf
│   ├── pmm.c                       # pmm_lock 保护的位图页分配器
│   ├── thread.c                    # TCB、Per-CPU 当前线程、优先级调度、延时/诊断
│   ├── timer.c                     # 8 槽软件定时器、SOFTIRQ/THREAD 上下文
│   ├── event.c                     # 32 位事件标志组与优先级唤醒
│   ├── msgq.c                      # 固定槽位消息队列
│   ├── mailbox.c                   # 单槽阻塞邮箱
│   ├── sync.c                      # 信号量、互斥锁、优先级继承
│   ├── smp.c                       # PSCI 从核启动、SGI work 派发、IPI、SMP 自测
│   ├── trap.c                      # 统一 IRQ 分发、异常诊断与停机
│   └── include/kernel/             # kprintf/pmm/thread/timer/event/msgq/mailbox/sync/smp/trap
└── scripts/
    ├── debug.sh                    # 自动启动 SMP QEMU(-s -S) 并调用 GDB
    └── debug.gdb                   # GDB 初始化脚本
```

### 3.1 分层约定

- `arch/<arch>/`：只放与 CPU 架构相关的内容，包括启动汇编、异常向量、上下文切换、中断开关和内存屏障封装。
- `bsp/<board>/`：只放与具体板卡相关的内容，包括链接脚本、UART/GIC/定时器初始化、外设基址和 QEMU 启动参数。
- `kernel/`：放与架构/板卡无关的内核机制，包括主入口、调度器、线程、物理内存分配、日志与通用异常策略。
- CMake 根据 `ARCH` 加载 `arch/${ARCH}/arch.cmake` 和 `cmake/${ARCH}-toolchain.cmake`，根据 `BOARD` 加载 `bsp/${BOARD}/board.cmake`。

## 4. 编译方法

在工程根目录执行：

```bash
# 1) 配置（默认 ARCH=aarch64, BOARD=qemu_virt）
cmake -B build -G Ninja -DARCH=aarch64 -DBOARD=qemu_virt

# 2) 编译（默认 QEMU SMP=4）
cmake --build build -j4

# 3) 可选：启用 MMU 恒等映射实验并指定 QEMU vCPU 数
cmake -S . -B build-mmu -G Ninja -DARCH=aarch64 -DBOARD=qemu_virt \
    -DBOARD_QEMU_SMP=1 -DMINI_OS_MMU_EXPERIMENT=ON
cmake --build build-mmu -j4
```

> `CMakeLists.txt` 会根据 `ARCH` 自动加载 `arch/${ARCH}/arch.cmake` 与 `cmake/${ARCH}-toolchain.cmake`。
> 根据 `BOARD` 自动加载 `bsp/${BOARD}/board.cmake`，并从中取得链接脚本和 QEMU 参数。
> `BOARD_QEMU_SMP` 默认由板级配置为 4，可通过 `-DBOARD_QEMU_SMP=1..8` 覆盖；`MINI_OS_MMU_EXPERIMENT` 默认 `OFF`。
> 所有已提交的 Stage 13 验证覆盖：默认/MMU ON × `SMP=1/SMP=4` 四组配置。

### 编译产物

| 文件 | 说明 |
| --- | --- |
| `build/kernel.elf` | ELF64 AArch64 可执行镜像，含调试符号，可直接被 QEMU `-kernel` 加载 |
| `build/kernel.bin` | 由 `objcopy -O binary` 生成的原始二进制镜像 |
| `build/kernel.map` | 链接映射文件，可用于检查符号地址与段布局 |
| `build/compile_commands.json` | 编译数据库，可供 clangd / IDE 使用 |

### 主要编译/链接选项

- C 编译：`-ffreestanding -fno-builtin -fno-stack-protector -fno-pie -mgeneral-regs-only -march=armv8-a -Wall -Wextra -Werror -O2 -g`
- 链接：`-nostdlib -nostartfiles -no-pie -Wl,-T,bsp/qemu_virt/linker.ld -Wl,--build-id=none -Wl,--gc-sections`
- 裸机环境不启用 FP/SIMD 寄存器保存（`-mgeneral-regs-only`），中断入口保持最简。

### 清理后重新编译

```bash
rm -rf build
cmake -B build -G Ninja -DARCH=aarch64 -DBOARD=qemu_virt
cmake --build build
```

## 5. 在 QEMU 中运行

### 方式一：使用 CMake 目标

```bash
cmake --build build --target run
```

串口输出到当前终端，按 `Ctrl-A` 然后按 `X` 退出 QEMU。

### 方式二：手动执行 QEMU

```bash
qemu-system-aarch64 \
    -machine virt,gic-version=2 \
    -cpu cortex-a72 \
    -m 128M \
    -smp 4 \
    -nographic \
    -kernel build/kernel.elf
```

### 预期输出（Stage 13，默认 4 核节选）

```
[smp] online=4 mask=0xf max=8 psci_probe=4 ret=-2

[mini-os] Hello OS!
[mmu] identity-map experiment disabled: Normal=Attr0 WBWA inner-shareable, Device=Attr1 nGnRnE
[pmm] kernel image: 0x40000000 - 0x4005ada0
[pmm] page size: 4096 bytes, usable pages: 32512, free pages: 32421
[pmm] allocator self-test PASSED
...
[mini-os] Stage 12: software timers, event flags, and mailboxes.
[mini-os] Stage 13: per-CPU state, spinlocks, PSCI CPU_ON, and SGIs (4 CPU online).
...
[stage12] soft timer/event flags/mailbox self-test PASSED
[smp] IPI ping/pong self-test PASSED (online=4 sent=3 pong=3)
[smp] spinlock IRQ-safe mutual-exclusion self-test PASSED (participants=4/4 errors=0 counter=192/192)
[smp] concurrent PMM alloc/free self-test PASSED (participants=4/4 errors=0 free=32421/32421)
[smp] per-CPU snapshot/MMU identity self-test PASSED (participants=4/4 seen=0xf mask=0xf snapshots=48 errors=0 mmu=0)
[smp] timer start/stop lock and final fire self-test PASSED (participants=4/4 errors=0 early=0 fired=1 elapsed=3 callbacks=1)
[stage13] SMP bring-up/IPI/locking self-test PASSED
[stack] WARNING: yield check failed for selftest(id=3): canary=BAD sp_range=OK ... isolated as FAULTED
[shell] Stage 13 shell ready (help, ps, diag, timers, ticks, smp)
[shell] >
```

`psci_probe=4 ret=-2` 表示探测 ID 0~7 时成功启动 3 个从核、加上启动核共 4 个在线；对不存在的 CPU ID 调用 PSCI 返回 `-2`（INVALID_PARAMETERS）后停止探测。栈告警是 Stage 11 故意破坏 canary 的隔离自测预期输出。MMU ON 实验下镜像结束地址约为 `0x4005d0a0`、空闲页数为 `32418`、快照自测输出 `mmu=1`；单核 `-DBOARD_QEMU_SMP=1` 时 IPI/快照分别输出 `online=1 sent=0 pong=0` 与 `seen=0x1 mmu=... snapshots=12`。`work` 和具体 tick 值会随宿主机速度变化。

定时器每 10ms 触发一次 IRQ；启动 CPU 在 EOI 后先处理到期软件定时器，再进行线程 canary/延时检查与调度。当前 shell 支持 `help`、`ps`、`diag`、`timers`、`ticks`、`smp`；`smp` 输出每核 ID、online mask、MMU 状态和 IPI/work 统计。

### 5.1 kprintf 格式支持

`kprintf()` 输出到 PL011 UART（`\n` 自动转为 `\r\n`）；`ksnprintf()` 格式化到内存缓冲区。

- 格式符：`%c`、`%s`、`%d`、`%i`、`%u`、`%x`、`%X`、`%p`、`%%`
- 长度修饰：`l`、`ll`、`z`
- 标志：`-`（左对齐）、`0`（零填充）
- 宽度：十进制数字，例如 `%08x`、`%-8s`、`%5d`
- 暂不支持：精度、浮点数、`+`/空格标志

### 5.2 异常向量与定时器中断

- 启动汇编将 `PSTATE.SPSel` 置 1（EL1h），使用 `SP_EL1`，对应向量表 `Current EL with SPx` 槽位。
- `arch/aarch64/vectors.S` 中的 `vector_table` 按 2KiB 对齐，16 个槽位（每项 0x80 字节）；EL1h 的 IRQ 槽位跳转到 `irq_entry`，其余槽位进入 `unexpected_entry` 并打印 ESR/ELR/FAR 等诊断信息后停机。
- `irq_entry` 保存 x0~x30、ELR_EL1、SPSR_EL1 到栈上的 `struct trap_frame`，调用 C 层统一分发函数 `irq_dispatch()`，返回后恢复现场并执行 `eret`。
- GICv2 使能 PPI 30（非安全物理定时器），`gic_ack()` 读取 `GICC_IAR`，处理完成后写 `GICC_EOIR`。定时器中断在 EOI 之后才调用调度器，避免把仍处于 active 状态的中断带到另一个线程。
- 定时器通过 `CNTFRQ_EL0` 获取频率，按 `TIMER_HZ=100` 计算重装值写入 `CNTP_TVAL_EL0`，并置 `CNTP_CTL_EL0.ENABLE=1`；每次中断重装 `CNTP_TVAL_EL0`。

### 5.3 物理内存布局与页分配器

- RAM 范围固定为 `0x40000000 - 0x48000000`（QEMU `-m 128M`），页大小 4 KiB。
- 内核镜像使用链接脚本导出的 `__kernel_start` / `__kernel_end` 标记；`__kernel_end` 包含 `.bss`、64 KiB 启动栈、7 个线程栈（7 × 16 KiB）、8 个从核启动栈（8 × 16 KiB，含启动核槽位）和位图。
- 顶部 1 MiB 预留（`BOARD_RAM_RESERVED_TOP`），避免分配器覆盖 QEMU 固件/设备树区域。
- 内核镜像与低地址区域在位图中标记为已占用；从 `__kernel_end` 向上按页对齐后开始分配。
- 位图使用 512 个 `uint64_t`（4 KiB）表示 32768 个物理页，位于内核 `.bss`，本身不会被分配出去。
- `alloc_page()` 按搜索提示扫描空闲位，返回 4 KiB 对齐的物理地址；无可用页时返回 `NULL`。
- `free_page()` 校验地址范围、页对齐、内核保留区与重复释放，非法地址会被忽略。
- 初始化后自检：连续申请 4 页、检查对齐/不与内核或其他页重叠、整页写入并校验、释放后计数恢复、重新申请并再次释放。

### 5.4 内核线程与上下文切换

- `MAX_THREADS=7`：1 个内建 idle + 最多 6 个内核线程；每个线程有 16 KiB 独立栈、2 字栈底 canary 与填充模式。TCB 保存栈指针、状态、32 级优先级、`wake_tick`、等待节点、运行/tick 计数和栈水位。
- `context_switch` 保存 x19~x30 与 SP（96 B 帧）；新线程从 `thread_trampoline` 进入入口，清除 `PSTATE.I` 后运行，入口返回自动 `thread_exit()`。
- 当前线程、`need_resched`、调度器 bootstrap SP 及 IRQ 嵌套计数均位于每核 `cpu_local`（`TPIDR_EL1`）；`sched_lock` 保护共享 TCB、就绪队列和延时链表，切换前释放，避免从核/中断持锁。
- `thread_yield()` 将当前线程重新入队并切到最高优先级 READY 线程；`os_delay(ticks)`/`os_sleep()` 以绝对 `wake_tick` 阻塞当前线程，到期由 `thread_tick()` 唤醒。
- 栈水位、SP 越界及 canary 在 tick、yield、reschedule 时校验；异常线程被标记 `FAULTED` 并隔离，不再入队。Stage 11 自测故意破坏 canary 以验证告警后 shell 仍可运行。
- `thread_snapshot()` 在 `sched_lock` 下关本地 IRQ 复制统计，供 `ps`/`diag` 使用。

### 5.5 抢占式优先级调度

- 调度器支持 32 条环形就绪队列 + 32 位 bitmap；`ready_dequeue_highest()` 用 ctz O(1) 选择最高优先级，同优先级按 `THREAD_TIMESLICE_TICKS=25`（250 ms）轮转。
- 定时器 IRQ 路径：`irq_entry` → `irq_dispatch()` → `timer_irq_handler()` 累加 tick → `gic_eoi()` → 到期软件定时器/softirq → `thread_tick()`。
- `ready_enqueue()` 发现更高优先级线程时设置每核 `need_resched`；普通 tick 在下次调度点抢占，UART IRQ 等唤醒路径在 EOI 后可立即 `thread_irq_preempt()`。
- 抢占时被切出线程的调用链保留在自己的栈上；定时器中断先 EOI 再切换，避免 active 状态跨线程。
- 仅启动 CPU（CPU0）拥有可运行线程和调度器；Stage 13 从核不参与调度，也不做线程迁移。

### 5.6 任务状态机、阻塞与 IPC

状态转换：

- `READY -> RUNNING`：调度器选中该线程。
- `RUNNING -> READY`：时间片到期、优先级变化或被 `thread_yield()` 让出。
- `RUNNING -> BLOCKED`：`os_delay()`、信号量/互斥锁/消息队列/邮箱/事件等待或阻塞收发。
- `BLOCKED -> READY`：延时到期、IPC 条件满足或超时；等待者按优先级唤醒。
- `RUNNING -> UNUSED`：线程退出；校验失败则进入 `FAULTED` 并被隔离。

Stage 8~12 机制：

- **同步**：计数/二值信号量、互斥锁、基本优先级继承；等待者阻塞而非忙等，`sem_post_from_isr()` 只唤醒不切换。
- **消息队列**：调用者提供固定槽位环形缓冲区，支持非阻塞、有限 tick 超时和永久等待；UART0 RX 中断写入 64 字节消息队列，交互 shell 解析 `help/ps/diag/timers/ticks/smp`。
- **事件标志组**：32 位 sticky flags，支持 any/all、超时与可选 clear-on-exit，按优先级唤醒所有满足条件的等待者。
- **单槽邮箱**：调用者提供槽位，支持定长数据/指针、超时、ISR 版本；阻塞 `send/recv` 由优先级等待队列管理。
- **软件定时器**：8 槽 deadline 升序链表（同 deadline FIFO）；period=0 单次、周期从当前 tick 重装且不补发。SOFTIRQ 回调在 timer IRQ EOI 后、`thread_tick()` 前关 IRQ 执行；THREAD 回调进入 16 项 job 环，由 timer service 线程执行。start/stop 通过 generation 丢弃陈旧 job，并统计 dropped/stale。
- 这些同步/IPC 接口主要面向启动 CPU 上的线程；从核共享 work 函数不得调用阻塞 IPC。

### 5.7 Stage 13 SMP 架构

- **CPU 上线**：`ARCH_MAX_CPUS=8`。QEMU `virt` DTB 声明 `psci.method="hvc"`，`arch/aarch64/psci.c` 使用 `hvc #0` 调用 PSCI `CPU_ON`（若误用 SMC 会在 QEMU 触发同步异常）。从核入口在 `smp_entry.S`，初始化 `TPIDR_EL1` CPU-local、`VBAR_EL1`、可选 MMU 恒等映射、GICv2 banked SGI 后置位 online mask，进入 WFE 空闲循环。
- **SGI/IPI 与 SPI 路由**：GICv2 SGI 通过 `gic_send_sgi()` 发送；SGI 2（`SMP_SGI_WORK`）派发 `smp_parallel_run()` 工作并等待 done mask，SGI 0/1 验证 ping/pong；`kernel/trap.c` 将 SGI 分派到 `smp_ipi_handler()`。`smp_parallel_run()` 期间启动 CPU 关本地 IRQ 并等待所有目标完成，工作函数须短小、不得阻塞。UART0 SPI（INTID 33）在 `gic_init()` 中通过 `GICD_ITARGETSR[33] = 0x01` 固定路由到启动 CPU0，避免多核下 SPI 目标位图未定义导致交互 shell 收不到输入。
- **每核与并发保护**：`arch/aarch64/cpu.c` 提供 CPU-local 访问；`arch/aarch64/include/arch/atomic.h` 提供 LDAR/STLR 与 LDXR/STXR 原子原语；自旋锁用 acquire/release 及 WFE/SEV 退避，并提供 IRQ-safe `spin_lock_irqsave()`/`spin_unlock_irqrestore()`。`sched_lock`、`pmm_lock`、`timer_lock`、`console_lock` 保护多核共享路径。
- **MMU**：默认关闭；`-DMINI_OS_MMU_EXPERIMENT=ON` 安装静态 4 KiB 对齐 L1 恒等映射，从核通过 `arch_mmu_init_secondary()` 启用同一映射；MMU 状态同时反映在各核 CPU-local 的 `cpu_local.mmu_enabled`。
- **自检失败判定**：日志出现 `UNEXPECTED EXCEPTION`、`[smp] ... errors=...` 或缺失 `[stage13] SMP bring-up/IPI/locking self-test PASSED` 即视为失败。
- **验收观察**：4 核默认运行应看到 `[smp] online=4 mask=0xf max=8 psci_probe=4 ret=-2`；IPI `sent=3 pong=3`；spinlock 互斥计数 `192/192`；并发 PMM 释放后 `32421/32421`；快照 `seen=0xf ... mmu=0`；定时器最终 `fired=1`。MMU ON + 4 核对应 `mmu=1`、空闲 `32418`、镜像结束约 `0x4005d0a0`。


## 6. GDB 调试

### 方式一：使用 CMake 一键调试

```bash
cmake --build build --target debug
```

该目标会：

1. 后台启动 QEMU，附加 `-s -S`（监听 `localhost:1234` 并停在复位入口）；
2. 运行 `gdb-multiarch`，自动连接目标，在 `kmain` 设置断点并继续执行；
3. 命中断点后进入交互式 GDB；退出 GDB 时自动结束 QEMU。

### 方式二：分终端手动调试

终端 1（启动 QEMU 并等待 GDB 连接）：

```bash
qemu-system-aarch64 \
    -machine virt,gic-version=2 \
    -cpu cortex-a72 \
    -m 128M \
    -smp 4 \
    -nographic \
    -kernel build/kernel.elf \
    -s -S
```

终端 2（启动 GDB）：

```bash
gdb-multiarch build/kernel.elf \
    -ex "set architecture aarch64" \
    -ex "target remote :1234" \
    -ex "break kmain" \
    -ex "continue"
```

常用 GDB 命令：

```
info registers pc sp cpsr   # 查看关键寄存器
x/8i $pc                    # 反汇编当前指令附近
stepi                       # 单步执行一条指令
break kmain                 # 在 kmain 下断点
break irq_dispatch          # 在中断分发入口下断点（配合定时器中断）
break timer_irq_handler     # 在定时器中断处理函数下断点
break context_switch        # 在上下文切换函数下断点
break thread_tick           # 在定时器抢占/唤醒调度点下断点
break os_delay              # 在阻塞延时入口下断点
break wake_expired          # 在到期唤醒检查处下断点
break thread_yield          # 在协作式让出点下断点
continue                    # 继续运行
layout src                  # 进入 TUI 源码视图（可选）
detach                      # 脱离目标，内核继续运行
quit                        # 退出 GDB
```

### 方式三：仅启动 QEMU 等待 GDB

```bash
cmake --build build --target qemu-gdb
```

QEMU 会停在复位入口等待 `gdb-multiarch` 连接 `localhost:1234`。

调试时串口输出同时记录在 `build/serial.log`（`debug` 目标）。

## 7. 常见问题

- **`gdb` 报错 `Undefined item: "aarch64"`**：使用的是 x86_64 专用 `gdb`，请改用 `gdb-multiarch`。
- **`gdb-multiarch: command not found`**：执行 `sudo apt-get install -y gdb-multiarch`。
- **`ninja: command not found`**：执行 `sudo apt-get install -y ninja-build`，或改用 `cmake -B build`（Makefile 生成器）。
- **GDB 连接 `:1234` 失败**：确认 QEMU 启动参数包含 `-s -S`，且端口 1234 未被其他 QEMU 实例占用。
- **修改链接脚本后未重新链接**：`kernel.elf` 已将 `bsp/qemu_virt/linker.ld` 声明为 `LINK_DEPENDS`，`cmake --build build` 会自动触发重新链接。
- **QEMU 窗口无输出**：确认使用 `-nographic`（或 `-serial stdio`）并加载的是 ELF 镜像 `build/kernel.elf`。
- **没有打印线程输出**：确认 `thread_create()` 返回非负值、`thread_start()` 被调用，且定时器 IRQ 正常（调度依赖 tick）。
- **只有一个线程持续运行、不切换**：确认 `THREAD_TIMESLICE_TICKS` 能被定时器 tick 整除、`irq_dispatch()` 在 EOI 后调用了 `thread_tick()`，并检查 `thread_trampoline` 是否执行了 `msr daifclr, #2`。
- **A 调用 `os_delay()` 后不恢复**：确认 `thread_tick()` 每个 tick 都调用了 `wake_expired()`，且 `wake_tick` 使用的是绝对 tick；同时检查定时器 tick 是否持续递增。
- **A 的 `elapsed` 比请求值大**：延时从 `os_delay()` 内部读取的当前 tick 开始计算；若日志在调用前打印时间戳，打印本身可能跨越一个 tick。当前演示在 `os_delay()` 前立即读取 `start`，正常情况下应看到精确的 100。
- **线程输出行互相穿插**：检查线程打印是否用 `arch_irq_disable()`/`arch_irq_enable()` 包裹；否则定时器可能在 `kprintf()` 中途抢占并切到另一个打印线程。
- **上下文切换后崩溃或卡死**：检查线程栈是否 16 字节对齐、初始上下文的 x19/x30 是否指向入口与 trampoline、`context_switch` 保存/恢复顺序是否与初始帧布局一致。
- **出现 `UNEXPECTED EXCEPTION`**：日志会打印 vector 编号、`ESR_EL1`、`ELR_EL1`、`FAR_EL1`、`SPSR_EL1` 以及 x0~x3，可结合 `aarch64-linux-gnu-objdump -d build/kernel.elf` 定位 faulting 指令。
- **`alloc_page()` 返回 `NULL`**：说明可用页已耗尽；检查 `pmm_free_pages()` 输出以及是否存在未释放的页。
- **修改了 QEMU 内存大小**：`bsp/qemu_virt/include/bsp/board.h` 中的 `BOARD_RAM_SIZE` 必须与 `bsp/qemu_virt/board.cmake` 的 `BOARD_QEMU_MEMORY` / QEMU `-m` 参数一致（当前固定 128 MiB），否则位图覆盖范围与实际 RAM 不符。
- **SMP 启动卡住或 PSCI 同步异常**：确认 QEMU `virt` DTB 的 PSCI method 为 `hvc`；当前 `arch/aarch64/psci.c` 使用 `hvc #0`，不要改回 `smc`。同时检查 `-smp` 与 `BOARD_QEMU_SMP` 一致、从核栈段与 online mask 初始化正常。
- **SMP 自测报 `errors` 或 IPI 计数不符**：检查 GICv2 SGI 在每核的 banked 初始化、从核 IRQ 是否开启、SGI ID 与 `SMP_SGI_WORK/SMP_SGI_PING/SMP_SGI_PONG` 是否一致，以及 `-DBOARD_QEMU_SMP` 是否与期望参与核数一致。
